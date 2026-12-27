// kin-graph: a small sendmail for Kin that hands one mail to Microsoft Graph.
//
//   kin-graph -i sanne@acme.example < message     what Kin runs
//   kin-graph --check                             signs in, sends nothing
//
// Kin reads the exit code as sent, not sent or unsure, and a wrong "not sent"
// mails someone twice. So 0 means only that Graph answered 202; the codes for
// "not sent" (EX_USAGE, EX_DATAERR, EX_UNAVAILABLE, EX_NOPERM, EX_CONFIG) mean
// that the mail never left this computer or that Graph clearly refused it; and
// everything else is EX_TEMPFAIL, which Kin takes as unsure. Nothing is tried twice.

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxyFactory>
#include <QNetworkReply>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QTimer>
#include <QUuid>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <sysexits.h>
#include <thread>
#include <unistd.h>

#include "mail.h"
#include "onceonly.h"
#include "outbound.h"
#include "settings.h"

namespace {

// Together well within mailTimeoutSeconds, after which Kin gives up on us.
const int commandSeconds = 20, signInSeconds = 20, sendSeconds = 50;
const int runSeconds = 100;   // and this for all of it, whatever it hangs on

// Graph takes 4 MB a request, and the mail goes in base64: 4 bytes for every 3.
// learn.microsoft.com/graph/use-the-api
const qsizetype mostBytes = 3000000;

// Graph answers first, keeps the mail in Drafts, and moves it to Sent Items
// once it is on its way. Kin's "Look in your Sent folder" comes after this.
// learn.microsoft.com/graph/outlook-things-to-know-about-send-mail
#define LOOK_LATER "; wait a few minutes, then look in Sent Items and also in Drafts, where a mail waits before it goes out"

// Why it ends here. One sentence without its full stop, as Kin puts it in one
// of its own, and never a secret, a token or a piece of the mail.
struct Stop { int code; QString why; };

struct Service { QString signIn, graph; double seconds = 1, runSeconds = ::runSeconds; };

#ifdef KIN_GRAPH_TEST
// Only in kin-graph-test, which is never installed: kin-graph itself has no way
// to be pointed elsewhere. This one talks to this computer, or to a name that
// can't exist, and nothing else.
Service service() {
    const Service s{qEnvironmentVariable("KIN_GRAPH_TEST_SIGN_IN"), qEnvironmentVariable("KIN_GRAPH_TEST_GRAPH"),
                    qEnvironmentVariable("KIN_GRAPH_TEST_SPEED", "1").toDouble(), qEnvironmentVariable("KIN_GRAPH_TEST_RUN", "100").toDouble()};
    for (const QString &url : {s.signIn, s.graph})
        if (const QString host = QUrl(url).host(); host != "127.0.0.1" && host != "nowhere.invalid")
            throw Stop{EX_USAGE, "the test program only talks to 127.0.0.1"};
    if (const QString trusted = qEnvironmentVariable("KIN_GRAPH_TEST_TRUST"); !trusted.isEmpty()) {
        QSslConfiguration tls = QSslConfiguration::defaultConfiguration();
        tls.setCaCertificates(QSslCertificate::fromPath(trusted));
        QSslConfiguration::setDefaultConfiguration(tls);
    }
    return s;
}
#else
Service service() {
    return {"https://login.microsoftonline.com", "https://graph.microsoft.com"};
}
#endif

// Whoever changes it first decides: a mail that may be on its way is never
// called "not sent", and once the time is up none goes on its way.
enum Stage { Before, Sending, TooLate };
std::atomic<Stage> stage = Before;

bool enter(Stage next) {
    Stage now = Before;
    return stage.compare_exchange_strong(now, next);
}

// Ends the program when its time is up, also when it hangs somewhere that has
// no limit of its own, such as a name lookup or stdin.
void endAfter(double seconds) {
    std::thread([seconds] {
        std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
        const bool before = enter(TooLate);
        const char *why = before ? "kin-graph ran out of time before the mail left, so nothing was sent; check this computer's connection and try again\n"
                                 : "kin-graph ran out of time while it gave Microsoft Graph the mail" LOOK_LATER "\n";
        [[maybe_unused]] const auto written = write(STDERR_FILENO, why, strlen(why));
        _exit(before ? EX_UNAVAILABLE : EX_TEMPFAIL);
    }).detach();
}

struct Config {
    QString path, tenant, client, secretFile, secretCommand, certificate;
    QStringList senders;
};

Config readConfig() {
    Config c;
    c.path = QFileInfo(ClientSettings::defaultPath()).path() + "/graph.toml";
    QFile file(c.path);
    if (!file.open(QIODevice::ReadOnly))
        throw Stop{EX_CONFIG, c.path + " can't be read; write it as Kin's README shows under Microsoft 365"};
    const auto toml = readToml(QString::fromUtf8(file.readAll()));
    static const QStringList known = {"tenant", "client", "senders", "secret_file", "secret_command", "certificate"};
    for (auto table = toml.begin(); table != toml.end(); ++table)
        for (auto it = table->begin(); it != table->end(); ++it)
            if (table.key() != "graph" || !known.contains(it.key()))
                throw Stop{EX_CONFIG, c.path + " may only have these under [graph]: " + known.join(", ") + "; a secret itself never goes in it"};

    const auto graph = toml["graph"];
    c.tenant = graph["tenant"].toString();
    c.client = graph["client"].toString();
    static const QRegularExpression tenant("\\A[A-Za-z0-9-]+(\\.[A-Za-z0-9-]+)*\\z"), client("\\A[0-9A-Fa-f]{8}(-[0-9A-Fa-f]{4}){3}-[0-9A-Fa-f]{12}\\z");
    if (!tenant.match(c.tenant).hasMatch() || QStringList{"common", "organizations", "consumers"}.contains(c.tenant.toLower()))
        throw Stop{EX_CONFIG, "tenant in " + c.path + " must be your Directory (tenant) ID"};
    if (!client.match(c.client).hasMatch())
        throw Stop{EX_CONFIG, "client in " + c.path + " must be the app's Application (client) ID"};
    static const QRegularExpression between("[,\\s]+");
    c.senders = graph["senders"].toString().split(between, Qt::SkipEmptyParts);
    if (c.senders.isEmpty() || !std::all_of(c.senders.begin(), c.senders.end(), isMailAddress))
        throw Stop{EX_CONFIG, "senders in " + c.path + " must be plain addresses in one pair of quotes, with commas between them"};

    const auto path = [&](const QString &key) {   // "~/…", or next to graph.toml
        const QString name = graph[key].toString();
        return name.isEmpty() ? name : name.startsWith("~/") ? QDir::homePath() + name.mid(1) : QFileInfo(c.path).dir().absoluteFilePath(name);
    };
    c.secretFile = path("secret_file");
    c.certificate = path("certificate");
    c.secretCommand = graph["secret_command"].toString().trimmed();
    if (int(c.secretFile.isEmpty()) + int(c.certificate.isEmpty()) + int(c.secretCommand.isEmpty()) != 2)
        throw Stop{EX_CONFIG, c.path + " must have exactly one of certificate, secret_file and secret_command"};
    return c;
}

QByteArray privateFile(const QString &path) {
    QFile file(path);
    struct stat st;
    if (!file.open(QIODevice::ReadOnly) || fstat(file.handle(), &st) != 0)
        throw Stop{EX_CONFIG, path + " can't be read"};
    if (st.st_uid != geteuid() || (st.st_mode & 077) != 0)
        throw Stop{EX_CONFIG, path + " must be yours and closed to everyone else; run chmod 600 on it"};
    return file.readAll();
}

// What a program says on stdout. What it says on stderr could hold a secret,
// so nobody sees that here.
QByteArray outputOf(QStringList command, const QByteArray &input, double seconds, const Stop &otherwise) {
    if (command.isEmpty())
        throw otherwise;
    QProcess p;
    p.setStandardErrorFile(QProcess::nullDevice());
    const QString program = command.takeFirst();
    p.start(program, command);
    if (p.waitForStarted()) {
        p.write(input);
        p.closeWriteChannel();
        if (p.waitForFinished(int(seconds * 1000)) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0)
            return p.readAllStandardOutput();
        p.kill();
        p.waitForFinished(1000);
    }
    throw otherwise;
}

QByteArray base64Url(const QByteArray &bytes) {
    return bytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
}

QByteArray jsonPart(const QJsonObject &o) {
    return base64Url(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

// A short-lived JWT that proves we hold the certificate's key, which stays
// here. Qt can't sign, so the openssl program does.
// learn.microsoft.com/entra/identity-platform/certificate-credentials
QByteArray assertion(const Config &c, const QString &audience, double seconds) {
    const QSslCertificate certificate(privateFile(c.certificate));
    if (certificate.isNull())
        throw Stop{EX_CONFIG, c.certificate + " has no certificate in it; it must hold the private key and the certificate, both as PEM"};
    const QDateTime now = QDateTime::currentDateTimeUtc();
    if (certificate.expiryDate() < now)
        throw Stop{EX_CONFIG, "the certificate in " + c.certificate + " has expired; make a new one and upload it to the app registration"};
    const QByteArray said = jsonPart({{"alg", "PS256"}, {"typ", "JWT"}, {"x5t#S256", QString::fromLatin1(base64Url(certificate.digest(QCryptographicHash::Sha256)))}})
                            + '.' + jsonPart({{"aud", audience}, {"iss", c.client}, {"sub", c.client}, {"jti", QUuid::createUuid().toString(QUuid::WithoutBraces)},
                                              {"nbf", now.toSecsSinceEpoch()}, {"exp", now.toSecsSinceEpoch() + 300}});
    // An empty passphrase, so a key that has one fails instead of asking for it.
    const QByteArray signature = outputOf({"openssl", "dgst", "-sha256", "-sigopt", "rsa_padding_mode:pss", "-sigopt", "rsa_pss_saltlen:digest",
                                           "-passin", "pass:", "-sign", c.certificate}, said, seconds,
                                          {EX_CONFIG, "openssl couldn't sign with " + c.certificate + "; it needs the openssl program and an RSA private key without a passphrase"});
    return said + '.' + base64Url(signature);
}

struct Answer {
    int status = 0;        // 0: none came
    QByteArray body;
    int retryAfter = 0;    // seconds
    bool taken = false;    // some of the request's body may have left
    QString trouble;       // why there is no status
};

// One POST over a connection of its own. No redirect is followed, and Qt
// checks the certificate.
Answer post(const QString &url, const QByteArray &type, const QByteArray &token, const QByteArray &data, double seconds) {
    OnceOnly body(data);
    QNetworkAccessManager net;
    QNetworkRequest request(QUrl(url, QUrl::StrictMode));
    request.setHeader(QNetworkRequest::ContentTypeHeader, type);
    request.setHeader(QNetworkRequest::ContentLengthHeader, data.size());
    request.setAttribute(QNetworkRequest::DoNotBufferUploadDataAttribute, true);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    if (!token.isEmpty())
        request.setRawHeader("Authorization", "Bearer " + token);
    QNetworkReply *reply = net.post(request, &body);
    QEventLoop loop;
    bool late = false;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QTimer::singleShot(int(seconds * 1000), reply, [&] { late = true; reply->abort(); });
    if (!reply->isFinished())
        loop.exec();

    Answer a;
    a.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    a.body = reply->readAll();
    a.retryAfter = reply->rawHeader("Retry-After").toInt();
    a.taken = body.taken();
    a.trouble = late ? "didn't answer in time"
                : reply->error() == QNetworkReply::SslHandshakeFailedError ? "has no certificate this computer trusts"
                : a.taken ? "broke off without an answer" : "couldn't be reached";
    return a;
}

// The number in "AADSTS7000215: …", or 0. The rest of the text isn't ours to repeat.
int signInError(const QByteArray &body) {
    return QJsonDocument::fromJson(body)["error_codes"][0].toInt();
}

QByteArray signIn(const Config &c, const Service &service) {
    const QString url = service.signIn + '/' + c.tenant + "/oauth2/v2.0/token";
    QList<std::pair<QByteArray, QByteArray>> fields = {
        {"client_id", c.client.toLatin1()}, {"grant_type", "client_credentials"}, {"scope", "https://graph.microsoft.com/.default"}};
    if (!c.certificate.isEmpty()) {
        fields << std::pair{"client_assertion_type", "urn:ietf:params:oauth:client-assertion-type:jwt-bearer"}
               << std::pair{"client_assertion", assertion(c, url, commandSeconds * service.seconds)};
    } else {
        const QByteArray secret = (c.secretFile.isEmpty()
            ? outputOf(QProcess::splitCommand(c.secretCommand), {}, commandSeconds * service.seconds,
                       {EX_CONFIG, "secret_command didn't give the secret; run it yourself to see why"})
            : privateFile(c.secretFile)).trimmed();
        if (secret.isEmpty() || secret.contains('\n'))
            throw Stop{EX_CONFIG, (c.secretFile.isEmpty() ? QString("secret_command") : c.secretFile) + " must give the client secret on one line, and nothing else"};
        fields << std::pair{"client_secret", secret};
    }
    QByteArray form;
    for (const auto &[name, value] : fields)
        form += (form.isEmpty() ? "" : "&") + name + '=' + value.toPercentEncoding();

    const Answer a = post(url, "application/x-www-form-urlencoded", {}, form, signInSeconds * service.seconds);
    if (a.status == 200) {
        const QByteArray token = QJsonDocument::fromJson(a.body)["access_token"].toString().toLatin1();
        static const QRegularExpression shape("\\A[A-Za-z0-9._~+/=-]+\\z");
        if (shape.match(QString::fromLatin1(token)).hasMatch())
            return token;
        throw Stop{EX_UNAVAILABLE, "Microsoft's sign-in gave an answer kin-graph can't read; try again later"};
    }
    if (a.status == 0)
        throw Stop{EX_UNAVAILABLE, "Microsoft's sign-in " + a.trouble + "; check this computer's connection and try again"};
    if (a.status != 400 && a.status != 401)
        throw Stop{EX_UNAVAILABLE, QString("Microsoft's sign-in isn't working (status %1); try again later").arg(a.status)};
    // learn.microsoft.com/entra/identity-platform/reference-error-codes
    const int code = signInError(a.body);
    throw Stop{EX_NOPERM, "Microsoft refused the sign-in" + (code ? QString(" (AADSTS%1)").arg(code) : QString()) + ": "
        + (code == 7000215 ? "the client secret is wrong; use the secret's Value, not its ID"
           : code == 7000222 ? "the client secret has expired; make a new one in the app registration"
           : code == 700016 ? "this tenant has no app with that client ID"
           : code == 90002 ? "there is no such tenant; check the Directory (tenant) ID"
           : code == 700027 ? "it doesn't know this certificate; upload it to the app registration"
                            : "check tenant, client and the secret or certificate in graph.toml")};
}

// The one sender, as graph.toml has it, of a message that goes to `recipient`
// and nobody else. `message` has LF line ends.
QString senderOf(const QByteArray &message, const QString &recipient, const QStringList &senders) {
    // Whatever isn't here could name another recipient or sender.
    static const QSet<QString> known = {"from", "to", "subject", "date", "message-id", "in-reply-to", "references", "mime-version",
                                        "content-type", "content-transfer-encoding", "content-language", "content-disposition"};
    static const QRegularExpression fold("\\n[ \\t]+"), header("\\A([A-Za-z0-9-]+):[ \\t]*(.*?)[ \\t]*\\z");
    // Bare, or after a name that is in quotes or has nothing special in it.
    static const QRegularExpression from("\\A(?:(?:\"(?:[^\"\\\\]|\\\\.)*\"|[^\"()<>@,:;\\\\]*)[ \\t]*<([^<>]*)>|([^<>]*))\\z");
    const qsizetype end = message.indexOf("\n\n");
    if (end < 0 || message.contains('\0') || message.contains('\r'))
        throw Stop{EX_DATAERR, "what came on stdin isn't a mail kin-graph can send"};
    QHash<QString, QString> headers;
    for (const QString &line : QString::fromLatin1(message.first(end)).replace(fold, " ").split('\n')) {
        const auto m = header.match(line);
        const QString name = m.captured(1).toLower();
        if (!m.hasMatch() || !known.contains(name) || headers.contains(name))
            throw Stop{EX_DATAERR, m.hasMatch() ? "kin-graph doesn't send a mail with this header, or with two of them: " + m.captured(1).left(40)
                                                : "the mail has a header kin-graph can't read"};
        headers.insert(name, m.captured(2));
    }
    if (headers["to"] != recipient)
        throw Stop{EX_DATAERR, "the mail's To isn't exactly the one address kin-graph was told to send to"};
    const auto m = from.match(headers["from"]);
    const QString sender = m.captured(1) + m.captured(2);
    if (!isMailAddress(sender))
        throw Stop{EX_DATAERR, "the mail's From isn't one plain address"};
    for (const QString &s : senders)
        if (s.compare(sender, Qt::CaseInsensitive) == 0)
            return s;
    throw Stop{EX_NOPERM, sender + " isn't one of the senders in graph.toml"};
}

QString send(const QString &recipient, const Service &to) {
    if (!isMailAddress(recipient))
        throw Stop{EX_USAGE, "the recipient isn't one plain e-mail address"};
    QFile in;
    if (!in.open(stdin, QIODevice::ReadOnly))
        throw Stop{EX_USAGE, "there is no mail on stdin"};
    QByteArray message = in.readAll().replace("\r\n", "\n");
    const Config config = readConfig();
    const QString sender = senderOf(message, recipient, config.senders);
    message.replace("\n", "\r\n");
    if (message.size() > mostBytes)
        throw Stop{EX_DATAERR, "the mail is larger than the 3 MB that Microsoft Graph takes, pictures and all; make it smaller"};
    const QByteArray token = signIn(config, to);
    if (!enter(Sending))
        throw Stop{EX_UNAVAILABLE, "kin-graph ran out of time before the mail left"};

    // learn.microsoft.com/graph/api/user-sendmail
    const Answer a = post(to.graph + "/v1.0/users/" + QString::fromLatin1(QUrl::toPercentEncoding(sender, "@")) + "/sendMail", "text/plain", token,
                          message.toBase64(), sendSeconds * to.seconds);
    static const QRegularExpression plain("\\A[A-Za-z_]{1,60}\\z");
    const QString code = QJsonDocument::fromJson(a.body)["error"]["code"].toString();
    const QString graph = "Microsoft Graph" + (plain.match(code).hasMatch() ? " (" + code + ")" : QString());
    switch (a.status) {
    case 202: return {};
    case 400: throw Stop{EX_DATAERR, graph + " says the request isn't right; send a plain mail to yourself to see whether it's this mail"};
    case 401: throw Stop{EX_NOPERM, graph + " didn't accept the sign-in; run kin-graph --check"};
    case 403: throw Stop{EX_NOPERM, graph + " doesn't let this app send as " + sender + "; give it Mail.Send for that mailbox, which can take two hours to work"};
    case 404: throw Stop{EX_CONFIG, graph + " knows no mailbox " + sender + "; the sender must be the name the mailbox signs in with"};
    case 413: throw Stop{EX_DATAERR, graph + " says the mail is too large; make it smaller"};
    case 429: throw Stop{EX_UNAVAILABLE, graph + " is getting too many requests; try again in " + (a.retryAfter > 60 ? QString("%1 minutes").arg((a.retryAfter + 59) / 60) : QString("a minute"))};
    case 0:
        if (!a.taken)
            throw Stop{EX_UNAVAILABLE, "Microsoft Graph " + a.trouble + ", so nothing was sent; check this computer's connection and try again"};
        throw Stop{EX_TEMPFAIL, "Microsoft Graph " + a.trouble + " after it was given the mail" LOOK_LATER};
    default: throw Stop{EX_TEMPFAIL, graph + QString(" was given the mail, but its answer (status %1) doesn't say whether it went" LOOK_LATER).arg(a.status)};
    }
}

QString check(const Service &service) {
    const Config config = readConfig();
    QString name, sender;
    const QString from = ClientSettings::read(ClientSettings::defaultPath()).mailFrom;
    if (!from.trimmed().isEmpty() && (!parseFrom(from, &name, &sender) || !config.senders.contains(sender, Qt::CaseInsensitive)))
        throw Stop{EX_NOPERM, "from under [mail] in kin.toml isn't one of the senders in graph.toml"};
    const QByteArray token = signIn(config, service);

    QStringList said = {"Settings: " + config.path + " is in order. It allows: " + config.senders.join(", ") + ".",
                        sender.isEmpty() ? "Kin: from under [mail] in kin.toml isn't set yet." : "Kin: it sends as " + sender + ", which is allowed.",
                        "Sign-in: Microsoft accepted it."};
    // Graph's tokens are for Graph to read, so this is a hint and never a reason to fail.
    const QJsonDocument claims = QJsonDocument::fromJson(QByteArray::fromBase64(token.split('.').value(1), QByteArray::Base64UrlEncoding));
    static const QRegularExpression plain("\\A[A-Za-z0-9.-]{1,80}\\z");
    QStringList roles;
    for (const QJsonValue &role : claims["roles"].toArray())
        if (plain.match(role.toString()).hasMatch())
            roles << role.toString();
    if (!claims.isObject())
        said << "Permission: the sign-in doesn't show what the app may do.";
    else if (roles.contains("Mail.Send"))
        said << "Permission: Mail.Send was granted in Entra ID. That is for EVERY mailbox of the organization, unless an application access policy limits it. "
                "To limit it to your senders, grant it in Exchange Online instead; see Kin's README.";
    else
        said << "Permission: none was granted in Entra ID. That is right when Mail.Send was granted in Exchange Online, for chosen mailboxes; that doesn't show here.";
    roles.removeAll("Mail.Send");
    if (!roles.isEmpty())
        said << "The app may also do this, which kin-graph never needs, so take it away: " + roles.join(", ") + ".";
    said << "Nothing was sent. What this can't see: whether these mailboxes exist and whether the app may send as them. "
            "Mail.Send has no way to ask, so send yourself a first mail.";
    return said.join('\n');
}

} // namespace

int main(int argc, char *argv[]) {
    // Qt's own warnings would end up in Kin's journal, and with logging turned
    // on in the environment they could hold the token.
    qInstallMessageHandler([](QtMsgType, const QMessageLogContext &, const QString &) {});
    QCoreApplication app(argc, argv);
    QNetworkProxyFactory::setUseSystemConfiguration(true);
    const QStringList args = app.arguments().mid(1);
    int code = 0;
    try {
        const Service to = service();
        endAfter(to.runSeconds);
        // --check and the like only stand alone: with Kin's "-i address" after
        // them, their exit code 0 would read as "sent".
        QString said;
        if (args.size() == 2 && args[0] == "-i")
            said = send(args[1], to);
        else if (args == QStringList{"--check"})
            said = check(to);
        else if (args == QStringList{"--version"})
            said = "kin-graph " KIN_VERSION;
        else
            throw Stop{EX_USAGE, "kin-graph takes \"-i <address>\" with a mail on stdin, as Kin runs it, or --check or --version alone"};
        if (!said.isEmpty())
            printf("%s\n", qPrintable(said));
    } catch (const Stop &stop) {
        fprintf(stderr, "%s\n", qPrintable(stop.why));
        code = stop.code;
    }
    // Not by way of exit(), where Qt waits for a name lookup that hangs.
    fflush(nullptr);
    _exit(code);
}
