#pragma once

// Deterministic, single-threaded *schedule model*, not the NimBLE API or ABI.
// ESP-IDF 6.1's FreeRTOS NPL marks an event queued before sending to a bounded
// FreeRTOS queue with portMAX_DELAY, and clears that flag on dequeue. The host
// dispatches dequeued events serially, provided their callbacks return. Split
// a put into begin, optional admission after blocking, and return so tests can
// choose interleavings. begin_put only records a blocked put; it does not block
// the calling stack, so a blocked put from a host callback requires special
// interpretation and can deadlock a real blocking dispatcher.
//
// Only recursive Queue::dispatch_one is prohibited. Other callbacks (including
// synchronous GAP or NOTIFY_TX callbacks) may run inside a dequeued callback.
// A modeled GAP item is a chosen host-visible boundary, NOT a claim that every
// real GAP event is a separate NPL event or that controller and host connection
// changes are simultaneous. Concurrent same-event puts, ISR, removal, teardown,
// scheduling fairness, and real memory ordering are omitted.
#include <cassert>
#include <cstddef>
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace host_fifo_model {
struct Event {
    std::string name;
    std::function<void()> callback;
    bool queued = false;
};

enum class PutState { Blocked, Enqueued, Returned };
struct Put {
    Event* event;
    PutState state;
};

class Queue {
public:
    explicit Queue(std::size_t capacity) : capacity_(capacity) { assert(capacity > 0); }

    Put begin_put(Event& event) {
        trace.push_back("put:" + event.name);
        if (event.queued) {
            trace.push_back("duplicate:" + event.name);
            return {&event, PutState::Returned};
        }
        event.queued = true;  // This also remains set while the producer is blocked.
        if (queue_.size() == capacity_) {
            trace.push_back("blocked:" + event.name);
            return {&event, PutState::Blocked};
        }
        enqueue(event);
        return {&event, PutState::Enqueued};
    }

    void admit(Put& put) {
        assert(put.state == PutState::Blocked && queue_.size() < capacity_);
        enqueue(*put.event);
        put.state = PutState::Enqueued;
    }

    void finish_put(Put& put) {
        assert(put.state == PutState::Enqueued);
        trace.push_back("return:" + put.event->name);
        put.state = PutState::Returned;
    }

    // Only queued dispatch is non-reentrant. Callbacks can invoke other
    // callbacks synchronously, and a full-queue host put can block forever.
    void dispatch_one() {
        assert(!dispatching_ && !queue_.empty());
        Event* event = queue_.front();
        queue_.pop_front();
        event->queued = false;
        trace.push_back("begin:" + event->name);
        dispatching_ = true;
        event->callback();
        dispatching_ = false;
        trace.push_back("end:" + event->name);
    }

    std::size_t size() const { return queue_.size(); }
    std::vector<std::string> trace;

private:
    void enqueue(Event& event) {
        queue_.push_back(&event);
        trace.push_back("enqueue:" + event.name);
    }
    std::size_t capacity_;
    std::deque<Event*> queue_;
    bool dispatching_ = false;
};
}  // namespace host_fifo_model
