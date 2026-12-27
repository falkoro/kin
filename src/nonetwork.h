#pragma once

#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QQmlNetworkAccessManagerFactory>

// What the window's QML gets for a network: none. Its pages and pictures are in
// the program and its data comes from Backend, so whatever still asks is a text
// that got drawn as HTML. Only the address that is a picture itself, data:,
// passes: the pictures in the mail preview. Kin's own calls to a server don't go
// through here.
class NoNetwork : public QQmlNetworkAccessManagerFactory {
public:
    QNetworkAccessManager *create(QObject *parent) override { return new Nothing(parent); }

private:
    class Nothing : public QNetworkAccessManager {
    public:
        using QNetworkAccessManager::QNetworkAccessManager;

    protected:
        QNetworkReply *createRequest(Operation op, const QNetworkRequest &request, QIODevice *data) override {
            const bool inside = request.url().scheme() == "data";
            return QNetworkAccessManager::createRequest(op, inside ? request : QNetworkRequest(), data);   // no address: an error
        }
    };
};
