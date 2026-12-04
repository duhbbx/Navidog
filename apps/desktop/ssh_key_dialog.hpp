#pragma once

#include <QString>

class QWidget;

// Selects a local private key. The paired public key is used for the fingerprint.
QString chooseSshKey(QWidget *parent, const QString &current = {}, const QString &action = {});
