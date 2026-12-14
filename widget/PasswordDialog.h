#ifndef PASSWORDDIALOG_H
#define PASSWORDDIALOG_H

#include "base/basedialog.h"
#include <QVector>
#include <functional>

class QLabel;
class QTimer;

/**
 * Phone style keyboard (12 keys) to type a password with the 3 hardware buttons:
 *   left / right: move,         center: press the key (again in 1 second: next character of this key)
 *   long left: show / hide,     long center: OK,     long right: abc -> ABC -> 123
 */
class PasswordDialog : public BaseDialog
{
    Q_OBJECT

public:
    /** Returns an error message, or an empty string if the password is accepted */
    using Validator = std::function<QString(const QString&)>;

    PasswordDialog(const QString& title, Validator validator, QWidget* parent = nullptr);

    QString password() const { return m_text; }

private:
    enum Mode { Lower, Upper, Digit };

    void moveKey(int step);
    void pressKey();
    void nextMode();
    void confirm();
    void endCycle();
    void setShown(bool shown);

    void showHint(const QString& text, const QString& color = "#9a9a9a");
    void refreshText();
    void refreshKeys();

    Validator        m_validator;
    QString          m_text;
    Mode             m_mode     = Lower;
    bool             m_shown    = false;
    int              m_key      = 0;
    int              m_charIndex = -1;  // Character of the current key that was just typed, -1: none
    QTimer*          m_cycleTimer;
    QLabel*          m_textLabel;
    QLabel*          m_hintLabel;
    QVector<QLabel*> m_keyLabels;
};

#endif // PASSWORDDIALOG_H
