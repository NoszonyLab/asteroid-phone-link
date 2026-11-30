// SPDX-License-Identifier: GPL-3.0-or-later
#include <QtQml>
#include <QtQuickTest>

#include "phonelink.h"

class Setup : public QObject
{
    Q_OBJECT
public slots:
    void applicationAvailable() { qmlRegisterType<PhoneLink>("org.asteroid.settings", 1, 0, "PhoneLink"); }
};

QUICK_TEST_MAIN_WITH_SETUP(daemon, Setup)
#include "main.moc"
