#pragma once
#include <QVariantList>

// occurrencesToday() is ordered by due time. A single button can target only
// one reminder. Do not expose upcoming, paused or historical events.
struct BoardReminder {
    qint64 id = 0;
    QString state;
    qint64 due = 0;
    QString title;

    static BoardReminder select(const QVariantList &today, qint64 previous) {
        BoardReminder selected, end{previous, QStringLiteral("cleared"), 0, {}};
        int best = 0;
        for (const auto &item : today) {
            const auto row = item.toMap();
            const auto id = row.value("occurrenceId").toLongLong();
            if (id <= 0 || row.value("paused").toBool()) continue;
            QString state = row.value("state").toString();
            if (state == "notified" && row.value("escalationLevel").toInt() >= 2)
                state = QStringLiteral("escalated");
            const int rank = state == "escalated" ? 3 : state == "notified" ? 2
                           : state == "snoozed" ? 1 : 0;
            BoardReminder entry{id, state, row.value("dueTs").toLongLong(),
                                row.value("title").toString()};
            if (rank > best) {
                best = rank;
                selected = entry;
            }
            if (previous == id && (state == "confirmed" || state == "missed"))
                end = entry;
        }
        return best ? selected : end;
    }
};
