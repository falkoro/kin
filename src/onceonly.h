#pragma once

#include <QIODevice>

#include <algorithm>
#include <cstring>

// A request body that can be read once. Qt sends some requests again by itself
// when the connection drops, up to three times, and which ones depends on its
// version; without a body to rewind to, it can't. It also knows whether Qt took
// any of it: if not, the request can't have arrived whole.
class OnceOnly : public QIODevice {
public:
    explicit OnceOnly(const QByteArray &bytes) : m_bytes(bytes) { open(QIODevice::ReadOnly | QIODevice::Unbuffered); }
    bool taken() const { return m_at > 0; }
    bool isSequential() const override { return true; }
    bool reset() override { return false; }
    bool atEnd() const override { return m_at == m_bytes.size(); }
    qint64 bytesAvailable() const override { return m_bytes.size() - m_at; }

protected:
    qint64 readData(char *data, qint64 most) override {
        const qint64 n = std::min<qint64>(most, m_bytes.size() - m_at);
        if (n == 0)
            return most == 0 ? 0 : -1;
        memcpy(data, m_bytes.constData() + m_at, size_t(n));
        m_at += n;
        return n;
    }
    qint64 writeData(const char *, qint64) override { return -1; }

private:
    const QByteArray m_bytes;
    qint64 m_at = 0;
};
