# Live search after a typing pause

A filter that rebuilds a long list can leave edits waiting behind earlier
searches on the window thread. Let the editor draw each keystroke and run
the filter once after the last change. The default delay is zero. Use zero
for cheap updates such as enabling a button or counting characters.

HaikuDepot waits 200 ms before applying a package search. Its
[filter view](../../src/apps/haikudepot/ui/FilterView.cpp) uses the same
message and target as before.

```cpp
BTextControl* filter = new BTextControl("Filter", "", NULL);
filter->SetModificationMessage(new BMessage(kFilter));
filter->SetModificationDelay(200000);
```

Read `filter->Text()` on the window looper when handling `kFilter`.
`ModificationDelay()` returns microseconds. A positive setting applies
from the next edit, including programmatic changes through `SetText()`.
A replacement that deletes and then inserts text produces one notification.
An invocation flushes a pending modification before the normal command.
Setting the delay to zero or a negative value flushes it too.
Replacing the modification message or detaching the control cancels
pending delivery. Archives preserve the delay and omit pending work.

See [Mobile Kit](MOBILE-KIT.md#delayed-search-version-8) for the touch
controls. Their `SetText()` is silent, which is useful when mirroring a
filter across presentations. Give asynchronous requests a generation
number so an older result cannot replace a newer one. A delay only
reduces how often work starts. Keep long-running work off the UI thread.

## Coalescing other work on a looper

Include `<MessageDebouncer.h>` and give the handler a
`BMessageDebouncer` member, constructed with the handler and a message
code reserved for that member. Keep the target alive, call the methods
on its looper, and cancel before removing the handler.

```cpp
// In the handler's class definition
BMessageDebouncer fRefresh { this, kRefreshDue };

// After a model change
if (fRefresh.Schedule(150000) != B_OK)
    Refresh();

// In MessageReceived()
if (message->what == kRefreshDue) {
    if (fRefresh.IsDue(message))
        Refresh();
    return;
}
```

Use a positive, finite delay in microseconds. An invalid interval returns
`B_BAD_VALUE` and leaves an earlier schedule alone. `IsPending()` reports
whether a wakeup is outstanding. `Cancel()` discards the work, including
a wakeup already queued for dispatch. A new schedule may move the
deadline earlier or later.

Moving the deadline later updates local state without registering another
timer. When the original wakeup arrives, `IsDue()` checks the generation
and rearms for any remaining time. It returns true once at the deadline,
or immediately if that rearm fails. Read the latest model state then.

Build and run `DelayedSearchTest` on air/OS to check timing, stale
wakeups, default delivery, commits and cancellation in a live window.
