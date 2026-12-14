#include "ValueEditDialog.h"
#include <QDate>
#include <QLabel>
#include <QVBoxLayout>

ValueEditDialog::ValueEditDialog(EditorSettingItem::Editor editor, const QVariant& value, QWidget* parent)
    : BaseDialog(tag::VALUE_EDIT_TAG, parent), m_editor(editor)
{
    if (m_editor == EditorSettingItem::Date) {
        auto date = QDate::fromString(value.toString(), Qt::ISODate);
        m_text = (date.isValid() ? date : QDate::currentDate()).toString(Qt::ISODate);
    } else {
        // Fixed width, so that every digit can be reached: 00000.000
        m_text = QString("%1").arg(qBound(0.0, value.toDouble(), 99999.999), 9, 'f', 3, QChar('0'));
    }

    auto content = new QWidget(this);
    auto layout  = new QVBoxLayout(content);
    m_valueLabel = new QLabel(content);
    m_valueLabel->setTextFormat(Qt::RichText);
    m_valueLabel->setAlignment(Qt::AlignCenter);
    m_errorLabel = new QLabel(content);
    m_errorLabel->setAlignment(Qt::AlignCenter);
    layout->addWidget(m_valueLabel);
    layout->addWidget(m_errorLabel);
    setContentView(content);

    setLeftAction(new ViewAction("+1", [this]() { increaseDigit(); return true; }));
    setLongLeftAction(new ViewAction("Cancel", [this]() { onCancelClick(); return true; }));
    setCenterAction(new ViewAction("OK", [this]() { confirm(); return true; }));
    setRightAction(new ViewAction("Next", [this]() { nextDigit(); return true; }));

    refresh();
}

QVariant ValueEditDialog::value() const
{
    if (m_editor == EditorSettingItem::Date) {
        return QDate::fromString(m_text, Qt::ISODate).isValid() ? QVariant(m_text) : QVariant();
    }
    return m_text.toDouble();
}

void ValueEditDialog::increaseDigit()
{
    const int digit = m_text.at(m_cursor).digitValue();
    m_text[m_cursor] = QChar('0' + (digit + 1) % 10);
    refresh();
}

void ValueEditDialog::nextDigit()
{
    do {
        m_cursor = (m_cursor + 1) % m_text.size();
    } while (!m_text.at(m_cursor).isDigit());
    refresh();
}

void ValueEditDialog::confirm()
{
    if (value().isNull()) {
        refresh("Invalid date");
        return;
    }
    onOkClick();
}

void ValueEditDialog::refresh(const QString& error)
{
    m_valueLabel->setText(QString("<span style='font-size:12pt'>%1<span style='background-color:#35b5e5; color:#000000'>%2</span>%3</span>")
                              .arg(m_text.left(m_cursor), m_text.mid(m_cursor, 1), m_text.mid(m_cursor + 1)));
    m_errorLabel->setText(error);
}
