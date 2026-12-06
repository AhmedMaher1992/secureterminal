#include <QSignalSpy>
#include <QtTest>

#include "terminal/TerminalTransport.h"

using namespace st::terminal;
Q_DECLARE_METATYPE(st::terminal::TransportState)

// Loopback fake proving the engine can be driven with no UI/SSH/ConPTY.
class LoopbackTransport : public TerminalTransport {
    Q_OBJECT
public:
    void open() override { setState(TransportState::Open); }
    void close() override { setState(TransportState::Closed); }
    void write(const QByteArray& data) override {
        if (m_state == TransportState::Open) {
            emit dataReceived(data);
        }
    }
    void resize(TerminalSize size) override { m_size = size; }
    TransportState state() const override { return m_state; }
    TerminalSize size() const { return m_size; }

private:
    void setState(TransportState s) {
        m_state = s;
        emit stateChanged(s);
    }
    TransportState m_state = TransportState::Closed;
    TerminalSize m_size;
};

class TestTransport : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qRegisterMetaType<TransportState>(); }

    void loopbackThroughInterface() {
        LoopbackTransport impl;
        TerminalTransport& t = impl;
        QSignalSpy data(&t, &TerminalTransport::dataReceived);
        QSignalSpy states(&t, &TerminalTransport::stateChanged);

        t.write("ignored");
        QCOMPARE(data.count(), 0);
        t.open();
        t.write("abc");
        t.resize({120, 40});
        QCOMPARE(data.count(), 1);
        QCOMPARE(data.first().first().toByteArray(), QByteArray("abc"));
        QCOMPARE(states.count(), 1);
        QCOMPARE(impl.size(), (TerminalSize{120, 40}));
    }

    void stateNames() {
        QVERIFY(toString(TransportState::Open) == "open");
        QVERIFY(toString(TransportState::Failed) == "failed");
    }
};

QTEST_MAIN(TestTransport)
#include "test_transport.moc"
