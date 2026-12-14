#ifndef VALUEEDITDIALOG_H
#define VALUEEDITDIALOG_H

#include "base/basedialog.h"
#include "model/basesettingitem.h"

class QLabel;

/**
 * Edits a date or a number digit by digit with the 3 hardware buttons:
 *   left: digit + 1,  right: next digit,  center: OK,  long left: cancel.
 */
class ValueEditDialog : public BaseDialog
{
    Q_OBJECT

public:
    ValueEditDialog(EditorSettingItem::Editor editor, const QVariant& value, QWidget* parent = nullptr);

    // Date: "yyyy-MM-dd" string, Number: double. Null if the text is not valid.
    QVariant value() const;

private:
    void increaseDigit();
    void nextDigit();
    void confirm();
    void refresh(const QString& error = QString());

    EditorSettingItem::Editor m_editor;
    QString m_text;
    int     m_cursor = 0;
    QLabel* m_valueLabel;
    QLabel* m_errorLabel;
};

#endif // VALUEEDITDIALOG_H
