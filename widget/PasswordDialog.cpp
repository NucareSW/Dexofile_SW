#include "PasswordDialog.h"
#include "config.h"
#include <QGridLayout>
#include <QLabel>
#include <QTimer>
#include <QVBoxLayout>

namespace {
constexpr int CYCLE_MS   = 1000;
constexpr int MAX_LENGTH = 64;
constexpr int MAX_HINTS  = 7;   // Characters shown around the current one
constexpr int COLUMNS    = 3;

struct Key {
    const char* label;  // "digit characters"
    const char* chars;  // The digit is the last one. Empty for DEL and CLOSE
};
// All the printable ASCII characters can be typed
const Key KEYS[] = {
    {"1 .@-_", ".@-_/:;1"}, {"2 abc", "abc2"}, {"3 def", "def3"},
    {"4 ghi", "ghi4"},      {"5 jkl", "jkl5"}, {"6 mno", "mno6"},
    {"7 pqrs", "pqrs7"},    {"8 tuv", "tuv8"}, {"9 wxyz", "wxyz9"},
    {"DEL", ""},            {"0 ,?!", " ,?!#$%&*()+=~'\"<>[]{}\\|^`0"}, {"CLOSE", ""},
};
constexpr int KEY_COUNT = sizeof(KEYS) / sizeof(KEYS[0]);
constexpr int KEY_DEL   = 9;
constexpr int KEY_CLOSE = 11;
}  // namespace

PasswordDialog::PasswordDialog(const QString& title, Validator validator, QWidget* parent)
    : BaseDialog(tag::PASSWORD_TAG, parent), m_validator(std::move(validator)), m_cycleTimer(new QTimer(this))
{
    setTitle(title);

    auto content = new QWidget(this);
    auto layout  = new QVBoxLayout(content);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(3);

    m_textLabel = new QLabel(content);
    m_textLabel->setTextFormat(Qt::PlainText);
    m_textLabel->setFixedSize(196, 22);
    m_textLabel->setStyleSheet("background-color: #5a5a5a; color: #f5f5f5; border-radius: 3px; padding-left: 3px;");
    m_hintLabel = new QLabel(content);
    m_hintLabel->setTextFormat(Qt::RichText);
    m_hintLabel->setAlignment(Qt::AlignCenter);
    m_hintLabel->setFixedHeight(18);
    layout->addWidget(m_textLabel);
    layout->addWidget(m_hintLabel);

    auto grid = new QGridLayout();
    grid->setSpacing(3);
    for (int i = 0; i < KEY_COUNT; i++) {
        auto label = new QLabel(content);
        label->setTextFormat(Qt::PlainText);
        label->setAlignment(Qt::AlignCenter);
        label->setFixedHeight(26);
        grid->addWidget(label, i / COLUMNS, i % COLUMNS);
        grid->setColumnStretch(i % COLUMNS, 1);
        m_keyLabels.append(label);
    }
    layout->addLayout(grid);
    setContentView(content);

    m_cycleTimer->setSingleShot(true);
    m_cycleTimer->setInterval(CYCLE_MS);
    connect(m_cycleTimer, &QTimer::timeout, this, &PasswordDialog::endCycle);

    setLeftAction(new ViewAction("<", [this]() { moveKey(-1); return true; }));
    setCenterAction(new ViewAction("Key", [this]() { pressKey(); return true; }));
    setLongCenterAction(new ViewAction("OK", [this]() { confirm(); return true; }));
    setRightAction(new ViewAction(">", [this]() { moveKey(1); return true; }));
    setLongRightAction(new ViewAction("Mode", [this]() { nextMode(); return true; }));

    setShown(false);
    refreshKeys();
    endCycle();
}

void PasswordDialog::moveKey(int step)
{
    m_key = (m_key + step + KEY_COUNT) % KEY_COUNT;
    endCycle();
    refreshKeys();
}

void PasswordDialog::pressKey()
{
    if (m_key == KEY_CLOSE) {
        onCancelClick();
        return;
    }
    if (m_key == KEY_DEL) {
        m_text.chop(1);
        endCycle();
        refreshText();
        return;
    }

    const QString chars = QString::fromLatin1(KEYS[m_key].chars);
    if (m_mode == Digit) {
        if (m_text.size() < MAX_LENGTH) m_text += chars.back();
        refreshText();
        return;
    }

    // Same key again: replace the character by the next one of this key
    if (m_charIndex >= 0) {
        m_charIndex = (m_charIndex + 1) % chars.size();
        m_text.chop(1);
    } else {
        if (m_text.size() >= MAX_LENGTH) return;
        m_charIndex = 0;
    }
    auto charAt = [&](int i) { return m_mode == Upper ? chars.at(i).toUpper() : chars.at(i); };
    m_text += charAt(m_charIndex);
    m_cycleTimer->start();
    refreshText();

    const int first = qBound(0, m_charIndex - MAX_HINTS / 2, qMax(0, chars.size() - MAX_HINTS));
    const int last  = qMin(first + MAX_HINTS, chars.size()) - 1;
    QString   hint;
    for (int i = first; i <= last; i++) {
        const auto text = charAt(i) == ' ' ? QString("SP") : QString(charAt(i)).toHtmlEscaped();
        hint += i == m_charIndex
                    ? QString("<span style='background-color:#35b5e5; color:#000000'>&nbsp;%1&nbsp;</span>").arg(text)
                    : QString("&nbsp;%1&nbsp;").arg(text);
    }
    showHint(hint, "#ffffff");
}

void PasswordDialog::nextMode()
{
    m_mode = m_mode == Lower ? Upper : m_mode == Upper ? Digit : Lower;
    endCycle();
    refreshKeys();
}

void PasswordDialog::confirm()
{
    endCycle();
    const auto error = m_validator ? m_validator(m_text) : QString();
    if (!error.isEmpty()) {
        showHint(error.toHtmlEscaped(), "#ff6060");
        return;
    }
    onOkClick();
}

void PasswordDialog::endCycle()
{
    m_cycleTimer->stop();
    m_charIndex = -1;
    showHint(m_mode == Lower ? "abc" : m_mode == Upper ? "ABC" : "123");
}

void PasswordDialog::setShown(bool shown)
{
    m_shown = shown;
    setLongLeftAction(new ViewAction(shown ? "Hide" : "Show", [this]() { setShown(!m_shown); return true; }));
    refreshText();
}

void PasswordDialog::showHint(const QString& text, const QString& color)
{
    m_hintLabel->setText(QString("<span style='color:%1'>%2</span>").arg(color, text));
}

void PasswordDialog::refreshText()
{
    const auto text  = (m_shown ? m_text : QString(m_text.size(), '*')) + '|';
    const int  width = m_textLabel->width() - 8;
    m_textLabel->setText(m_textLabel->fontMetrics().elidedText(text, Qt::ElideLeft, width));
}

void PasswordDialog::refreshKeys()
{
    for (int i = 0; i < KEY_COUNT; i++) {
        const bool control = i == KEY_DEL || i == KEY_CLOSE;
        auto       label   = QString::fromLatin1(KEYS[i].label);
        if (!control && m_mode == Digit) label = label.left(1);
        if (!control && m_mode == Upper) label = label.toUpper();
        m_keyLabels[i]->setText(label);
        m_keyLabels[i]->setStyleSheet(QString("background-color: %1; color: #f0f0f0; border-radius: 3px; border: 2px solid %2;")
                                          .arg(i == KEY_DEL ? "#7f2a2a" : i == KEY_CLOSE ? "#5f5f5f" : "#3a3a3a",
                                               i == m_key ? "#f0c24b" : "transparent"));
    }
}
