# Platform gaps and verification

This first pass looks at work a person can do in both desktop and touch
apps. It compares specific behaviors with other systems. Multi-user
support is outside this review.

## Live search

[AppKit search fields](https://developer.apple.com/documentation/appkit/nssearchfield/sendssearchstringimmediately)
can wait for a pause in typing. Kotlin's
[Flow debounce operator](https://kotlinlang.org/api/kotlinx.coroutines/kotlinx-coroutines-core/kotlinx.coroutines.flow/debounce.html)
delivers the most recent value after a quiet period.

In air/OS, HaikuDepot rebuilt the filter specification for each change.
Mobile settings rebuilt entire lists. Both paths also reported the
temporary deletion during a text replacement. The
[delayed search APIs](DELAYED-SEARCH.md) give each control a choice of
immediate feedback or one update after typing stops.

- [App Kit timer #714](https://github.com/airos-works/haiku/issues/714)
- [Desktop filtering #715](https://github.com/airos-works/haiku/issues/715)
- [Mobile Kit filtering #716](https://github.com/airos-works/haiku/issues/716)

Run `DelayedSearchTest` and try replacing a search with another query
in HaikuDepot. In MobilePlayground, choose **Input → Search**, enter
`berry`, then switch from All to Yellow. Expect two matches, then none.
Cancel should clear the search while retaining the selected scope.

## Notification actions

[Android's notification builder](https://developer.android.com/reference/androidx/core/app/NotificationCompat.Builder)
lets an app add actions through its public API. Both air/OS shells
supported buttons and replies through private archive fields.
[`BNotification::SendWithReply()`](NOTIFICATIONS.md) now exposes those
actions to apps ([#717](https://github.com/airos-works/haiku/issues/717)).
Verify that activating a button identifies the
chosen action and that replacement, dismissal and timeout produce the
expected replies in both shells.

## Reduced motion

[AppKit](https://developer.apple.com/documentation/appkit/nsworkspace/accessibilitydisplayshouldreducemotion)
offers a system preference and notifies running apps when it changes.
Mobile Kit reads a settings file on the UI thread at the start of an
interaction. Desktop controls lack a shared query.
[Issue #718](https://github.com/airos-works/haiku/issues/718) tracks a
shared setting. Verify a change in an already open window, persistence
after restart and the absence of repeated file reads during interaction.
