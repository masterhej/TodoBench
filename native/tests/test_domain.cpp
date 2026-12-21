// SPDX-License-Identifier: GPL-3.0-or-later
#include "domain/filter.h"
#include "domain/filter_session.h"
#include "domain/recurrence.h"
#include "domain/reminder_scheduler.h"
#include "domain/reminders.h"
#include "domain/time_types.h"
#include "domain/timezone.h"
#include "tb_test.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace todobench;

TB_TEST(dailyViewsAndNotesSearch) {
    TaskRecord task;
    task.title = "Shopping";
    task.body = "Remember oat milk";
    task.due_yaml = "2026-09-22";
    const CivilDate today{2026, 9, 22};
    TB_VERIFY(matches_filter(task, compile_filter("oat milk due:today").spec, today));
    TB_VERIFY(!matches_filter(task, compile_filter("due:today").spec, today.add_days(1)));
    TB_VERIFY(matches_filter(task, compile_filter("due:overdue").spec, today.add_days(1)));
    TB_VERIFY(matches_filter(task, compile_filter("due:upcoming").spec, today.add_days(-7)));
    TB_VERIFY(!matches_filter(task, compile_filter("due:upcoming").spec, today.add_days(-8)));
    TB_VERIFY(!compile_filter("due:unknown").error.empty());
}

TB_TEST(snoozeAfterDelivery) {
    const auto now = InstantMs::now_utc();
    const auto reminder = schedule_reminders("task", "occurrence", now, {{"due", 0}}).front();
    ReminderScheduler scheduler([](const auto&) { return true; });
    scheduler.replace_schedule({reminder});
    TB_COMPARE(scheduler.deliver_due(now), std::size_t(1));
    TB_VERIFY(scheduler.snooze(reminder, now.add_seconds(600)));
    TB_COMPARE(scheduler.deliver_due(now.add_seconds(599)), std::size_t(0));
    TB_COMPARE(scheduler.deliver_due(now.add_seconds(600)), std::size_t(1));
}

TB_TEST(archivedProjectsAreExcluded) {
    ProjectRecord parent;
    parent.id = "parent";
    parent.archived = true;
    ProjectRecord child;
    child.id = "child";
    child.parent_id = parent.id;
    const std::unordered_map<std::string, ProjectRecord> projects{{parent.id, parent}, {child.id, child}};
    TaskRecord task;
    task.project_id = child.id;
    TB_VERIFY(!matches_filter(task, compile_filter("").spec, projects));
    TB_VERIFY(matches_filter(task, compile_filter("include_archived:true").spec, projects));
}

TB_TEST(typedFiltersMatchTasks) {
    TaskRecord task;
    task.title = "Review Release Notes";
    task.project_id = "work";
    task.tags = {"release", "qa"};
    task.status = TaskStatus::Todo;
    task.priority = Priority::High;
    task.due_yaml = "2026-09-10";
    const auto compiled = compile_filter("\"release notes\" tag:qa status:todo priority:high due_to:2026-09-30");
    TB_VERIFY(compiled.error.empty());
    TB_VERIFY(matches_filter(task, compiled.spec));
    const auto reordered = compile_filter("notes Review");
    TB_VERIFY(matches_filter(task, reordered.spec));
}

TB_TEST(invalidFilterRetainsError) {
    const auto compiled = compile_filter("status:unknown");
    TB_VERIFY(!compiled.error.empty());
}

TB_TEST(filterSessionRetainsLastValidResults) {
    FilterSession session;
    TB_VERIFY(session.update("status:todo"));
    const auto active = session.active_filter();
    TB_VERIFY(!session.update("status:not-a-status"));
    TB_COMPARE(session.expression(), "status:todo");
    TB_VERIFY(session.active_filter().statuses == active.statuses);
    TaskRecord todo;
    todo.title = "Keep visible";
    todo.status = TaskStatus::Todo;
    TaskRecord done;
    done.title = "Hide after valid filter";
    done.status = TaskStatus::Done;
    TB_VERIFY(matches_filter(todo, session.active_filter()));
    TB_VERIFY(!matches_filter(done, session.active_filter()));
    TB_VERIFY(!session.error().empty());
    session.clear();
    TB_VERIFY(session.expression().empty());
    TB_VERIFY(session.error().empty());
    TB_VERIFY(session.active_filter().statuses.empty());
}

TB_TEST(filterSessionRemovesTokens) {
    FilterSession session;
    TB_VERIFY(session.update("\"release notes\" status:todo priority:high"));
    TB_COMPARE(session.tokens().size(), std::size_t(3));
    TB_VERIFY(session.remove_token(1));
    TB_COMPARE(session.expression(), "\"release notes\" priority:high");
    TB_VERIFY(session.active_filter().statuses.empty());
    TB_COMPARE(session.active_filter().priorities.size(), std::size_t(1));
    TB_VERIFY(session.remove_token(0));
    TB_COMPARE(session.expression(), "priority:high");
    TB_COMPARE(session.tokens().size(), std::size_t(1));
}

TB_TEST(projectFilterIncludesNestedProjects) {
    ProjectRecord parent;
    parent.id = "parent";
    ProjectRecord child;
    child.id = "child";
    child.parent_id = "parent";
    ProjectRecord grandchild;
    grandchild.id = "grandchild";
    grandchild.parent_id = "child";
    const std::unordered_map<std::string, ProjectRecord> projects{
        {parent.id, parent}, {child.id, child}, {grandchild.id, grandchild}};

    TaskRecord nested;
    nested.project_id = "grandchild";
    const auto compiled = compile_filter("project:parent");
    TB_VERIFY(compiled.error.empty());
    TB_VERIFY(compiled.spec.include_subprojects);
    TB_VERIFY(matches_filter(nested, compiled.spec, projects));
    auto direct_only = compiled.spec;
    direct_only.include_subprojects = false;
    TB_VERIFY(!matches_filter(nested, direct_only, projects));
}

TB_TEST(projectFilterAcceptsDisplayName) {
    ProjectRecord project;
    project.id = "123e4567-e89b-12d3-a456-426614174123";
    project.display_name = "Client Work";
    TaskRecord task;
    task.project_id = project.id;
    const auto compiled = compile_filter("project:\"Client Work\"");
    TB_VERIFY(compiled.error.empty());
    TB_VERIFY(matches_filter(task, compiled.spec, {{project.id, project}}));
}

TB_TEST(textNormalizationPreservesUnicodeMatching) {
    TaskRecord task;
    task.title = "Ｒｅｌｅａｓｅ CAFÉ";
    TB_VERIFY(matches_filter(task, compile_filter("release café").spec));
    task.title = "RELEASE review";
    TB_VERIFY(matches_filter(task, compile_filter("release REVIEW").spec));
    TB_VERIFY(!matches_filter(task, compile_filter("release missing").spec));
}

TB_TEST(largeFilterIndexStaysResponsive) {
    std::vector<TaskRecord> tasks;
    tasks.reserve(10000);
    for (int index = 0; index < 10000; ++index) {
        TaskRecord task;
        task.id = std::to_string(index);
        task.title = index % 2 == 0 ? "Release review" : "Inbox note";
        tasks.push_back(std::move(task));
    }
    const auto compiled = compile_filter("release review");
    TB_VERIFY(compiled.error.empty());
    std::vector<long long> samples;
    samples.reserve(20);
    for (int sample = 0; sample < 20; ++sample) {
        const auto started = std::chrono::steady_clock::now();
        std::size_t matches = 0;
        for (const auto& task : tasks) matches += matches_filter(task, compiled.spec) ? 1U : 0U;
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
        TB_COMPARE(matches, std::size_t(5000));
        samples.push_back(elapsed);
    }
    std::sort(samples.begin(), samples.end());
    TB_COMPARE(samples.size(), std::size_t(20));
    TB_VERIFY(samples[19] < 100);
}

TB_TEST(monthlyRecurrenceClampsMonthEnd) {
    RecurrenceRule rule;
    rule.enabled = true;
    rule.unit = RecurrenceUnit::Months;
    rule.month_day = 31;
    const auto anchor = ZonedDateTime::from_civil({2026, 1, 31}, {9, 0, 0, 0}, "UTC");
    const auto next = next_occurrence(rule, anchor, {});
    const CivilDate expected{2026, 2, 28};
    TB_COMPARE(next.date, expected);
}

TB_TEST(remindersScheduleAndDeduplicate) {
    const auto due = InstantMs::from_utc({2026, 9, 4}, {9, 0, 0, 0});
    const auto scheduled =
        schedule_reminders("task", "occurrence-1", due, {{"one-hour", 60}, {"at-due", 0}, {"invalid", -1}});
    TB_COMPARE(scheduled.size(), std::size_t(2));
    TB_COMPARE(scheduled[0].reminder_id, "one-hour");
    TB_COMPARE(scheduled[0].fire_at, due.add_seconds(-3600));
    const auto key = reminder_delivery_key(scheduled[0]);
    const auto pending = undelivered_reminders(scheduled, {key});
    TB_COMPARE(pending.size(), std::size_t(1));
    TB_COMPARE(pending[0].reminder_id, "at-due");
}

TB_TEST(missedRemindersSummarizeWithoutStorms) {
    const auto due = InstantMs::from_utc({2026, 9, 4}, {9, 0, 0, 0});
    const auto scheduled = schedule_reminders("task", "occurrence-1", due, {{"early", 120}, {"late", 10}});
    const auto summary = summarize_missed_reminders(scheduled, due);
    TB_COMPARE(summary.count, 2);
    TB_COMPARE(summary.earliest, due.add_seconds(-7200));
    TB_COMPARE(summary.latest, due.add_seconds(-600));
}

TB_TEST(schedulerDeliversDueItemsOnce) {
    const auto due = InstantMs::from_utc({2026, 9, 4}, {9, 0, 0, 0});
    const auto reminders = schedule_reminders("task", "occurrence", due, {{"early", 60}, {"at-due", 0}});
    std::vector<std::string> delivered;
    ReminderScheduler scheduler([&delivered](const ScheduledReminder& reminder) {
        delivered.push_back(reminder.reminder_id);
        return true;
    });
    scheduler.replace_schedule(reminders);
    TB_COMPARE(scheduler.deliver_due(due.add_seconds(-3601)), std::size_t(0));
    TB_COMPARE(scheduler.deliver_due(due), std::size_t(2));
    TB_COMPARE(scheduler.deliver_due(due.add_seconds(60)), std::size_t(0));
    TB_COMPARE(delivered.size(), std::size_t(2));
    TB_COMPARE(delivered[0], "early");
    TB_COMPARE(delivered[1], "at-due");
}

TB_TEST(schedulerSupportsSnooze) {
    const auto due = InstantMs::from_utc({2026, 9, 4}, {9, 0, 0, 0});
    const auto reminder = schedule_reminders("task", "occurrence", due, {{"one", 0}}).front();
    std::vector<std::string> delivered;
    ReminderScheduler scheduler([&delivered](const ScheduledReminder& value) {
        delivered.push_back(value.reminder_id);
        return true;
    });
    scheduler.replace_schedule({reminder});
    TB_VERIFY(scheduler.snooze(reminder, due.add_seconds(600)));
    TB_COMPARE(scheduler.deliver_due(due), std::size_t(0));
    TB_COMPARE(scheduler.deliver_due(due.add_seconds(599)), std::size_t(0));
    TB_COMPARE(scheduler.deliver_due(due.add_seconds(600)), std::size_t(1));
    TB_COMPARE(scheduler.deliver_due(due.add_seconds(601)), std::size_t(0));
    TB_COMPARE(delivered.size(), std::size_t(1));
}

TB_TEST(schedulerMissedSummaryHonorsSnooze) {
    const auto due = InstantMs::from_utc({2026, 9, 4}, {9, 0, 0, 0});
    const auto reminder = schedule_reminders("task", "occurrence", due, {{"one", 0}}).front();
    ReminderScheduler scheduler([](const ScheduledReminder&) { return true; });
    scheduler.replace_schedule({reminder});
    const auto snoozed_until = due.add_seconds(3600);
    TB_VERIFY(scheduler.snooze(reminder, snoozed_until));
    TB_COMPARE(scheduler.missed_summary(due.add_seconds(3599)).count, 0);
    const auto summary = scheduler.missed_summary(snoozed_until);
    TB_COMPARE(summary.count, 1);
    TB_COMPARE(summary.earliest, snoozed_until);
    TB_COMPARE(summary.latest, snoozed_until);
}

TB_TEST(schedulerSnoozeStateRestores) {
    const auto due = InstantMs::from_utc({2026, 9, 4}, {9, 0, 0, 0});
    const auto reminder = schedule_reminders("task", "occurrence", due, {{"one", 0}}).front();
    ReminderScheduler source([](const ScheduledReminder&) { return true; });
    source.replace_schedule({reminder});
    const auto until = due.add_seconds(600);
    TB_VERIFY(source.snooze(reminder, until));
    ReminderScheduler restored([](const ScheduledReminder&) { return true; });
    restored.replace_schedule({reminder});
    restored.restore_snoozed(source.snoozed_values());
    TB_VERIFY(restored.snoozed_until(reminder) != nullptr);
    TB_COMPARE(*restored.snoozed_until(reminder), until);
    TB_COMPARE(restored.deliver_due(due.add_seconds(599)), std::size_t(0));
    TB_COMPARE(restored.deliver_due(until), std::size_t(1));
}

TB_TEST(weeklyRecurrenceSkipsMissedSlots) {
    RecurrenceRule rule;
    rule.enabled = true;
    rule.unit = RecurrenceUnit::Weeks;
    rule.interval = 1;
    const auto due = ZonedDateTime::from_civil({2026, 8, 7}, {9, 0, 0, 0}, "UTC");
    const auto completion = ZonedDateTime::from_civil({2026, 9, 4}, {12, 0, 0, 0}, "UTC");
    const auto next = next_occurrence(rule, due, completion);
    TB_VERIFY(next.date > completion.date);
    TB_COMPARE(next.date.iso_weekday(), due.date.iso_weekday());
}

TB_TEST(weeklyRecurrenceHonorsIntervalAndSelectedDays) {
    RecurrenceRule rule;
    rule.enabled = true;
    rule.unit = RecurrenceUnit::Weeks;
    rule.interval = 2;
    rule.weekdays = {1, 5};
    const auto friday = ZonedDateTime::from_civil({2026, 9, 4}, {9, 0, 0, 0}, "UTC");
    const auto next = next_occurrence(rule, friday, {});
    const CivilDate expected{2026, 9, 14};
    TB_COMPARE(next.date, expected);
    TB_COMPARE(next.date.iso_weekday(), 1);
}

TB_TEST(yearlyRecurrenceClampsLeapDay) {
    RecurrenceRule rule;
    rule.enabled = true;
    rule.unit = RecurrenceUnit::Years;
    rule.month = 2;
    rule.month_day = 29;
    const auto anchor = ZonedDateTime::from_civil({2024, 2, 29}, {9, 0, 0, 0}, "UTC");
    const auto next = next_occurrence(rule, anchor, {});
    const CivilDate expected{2025, 2, 28};
    TB_COMPARE(next.date, expected);
}

TB_TEST(recurrenceKeepsTimezoneAcrossDst) {
    RecurrenceRule rule;
    rule.enabled = true;
    rule.unit = RecurrenceUnit::Days;
    TB_VERIFY(is_valid_iana_timezone("America/New_York"));
    const auto anchor = ZonedDateTime::from_civil({2026, 3, 7}, {1, 30, 0, 0}, "America/New_York");
    const auto next = next_occurrence(rule, anchor, {});
    TB_COMPARE(next.tz_id, "America/New_York");
    TB_VERIFY(next.valid());
    TB_VERIFY(next.instant > anchor.instant);
}

TB_TEST(afterCompletionUsesCompletionTime) {
    RecurrenceRule rule;
    rule.enabled = true;
    rule.mode = RecurrenceMode::AfterCompletion;
    rule.unit = RecurrenceUnit::Weeks;
    const auto completion = ZonedDateTime::from_civil({2026, 9, 4}, {12, 0, 0, 0}, "UTC");
    const auto next = next_occurrence(rule, {}, completion);
    const auto expected = completion.add_days(7);
    TB_COMPARE(next.date, expected.date);
    TB_COMPARE(next.time, expected.time);
    TB_COMPARE(next.tz_id, expected.tz_id);
    TB_COMPARE(next.instant, expected.instant);
}

TB_TEST_MAIN()
