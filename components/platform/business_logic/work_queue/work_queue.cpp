#include "business_logic/work_queue/work_queue.h"

#include <stdexcept>

#include "db_schema/work_items.h"
#include "sql_util/table_helpers/work_items.h"

namespace Work {

namespace {

WorkItem ToWorkItem(const KeyValueTable& row) {
    auto text = [&](std::string_view column) { return row.at(std::string(column)); };
    auto number = [&](std::string_view column) { return std::stoll(text(column)); };
    WorkItem item;
    item.id = number(DbSchema::kWorkItemsId);
    item.kind = text(DbSchema::kWorkItemsKind);
    item.itemKey = text(DbSchema::kWorkItemsItemKey);
    item.payload = text(DbSchema::kWorkItemsPayload);
    item.sequenceId = number(DbSchema::kWorkItemsSequenceId);
    item.status = text(DbSchema::kWorkItemsStatus);
    item.createdUs = number(DbSchema::kWorkItemsCreatedUs);
    item.deadlineUs = number(DbSchema::kWorkItemsDeadlineUs);
    return item;
}

}  // namespace

WorkQueue::WorkQueue(DatabaseHelper databaseHelper) : databaseHelper_(databaseHelper) {}

std::optional<WorkItem> WorkQueue::Start(Transaction& transaction, std::string_view kind,
                                         std::string_view itemKey, std::string_view payload,
                                         int64_t timeoutUs) {
    if (kind.empty() || itemKey.empty()) {
        throw std::invalid_argument("A work item needs a kind and a key");
    }
    if (timeoutUs <= 0) {
        throw std::invalid_argument("A work item's timeout must be positive");
    }
    KeyValueTable row = TableHelpers::WorkItems(databaseHelper_)
                            .StartOrTakeOver(transaction, kind, itemKey, payload, timeoutUs);
    if (row.empty()) {
        return std::nullopt;
    }
    return ToWorkItem(row);
}

bool WorkQueue::Finish(Transaction& transaction, int64_t id, int64_t sequenceId) {
    return TableHelpers::WorkItems(databaseHelper_).DeleteIfCurrent(transaction, id, sequenceId);
}

bool WorkQueue::Cancel(Transaction& transaction, int64_t id) {
    return TableHelpers::WorkItems(databaseHelper_).SetCancelled(transaction, id);
}

int64_t WorkQueue::DeleteExpired(Transaction& transaction, int64_t nowUs) {
    return TableHelpers::WorkItems(databaseHelper_).DeleteExpired(transaction, nowUs);
}

std::vector<WorkItem> WorkQueue::List(Transaction& transaction, std::string_view kind) {
    std::vector<WorkItem> items;
    for (const KeyValueTable& row :
         TableHelpers::WorkItems(databaseHelper_).GetWorkItemsByKind(transaction, kind)) {
        items.push_back(ToWorkItem(row));
    }
    return items;
}

}  // namespace Work
