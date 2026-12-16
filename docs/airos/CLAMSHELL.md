# Clamshell mode

A laptop with its lid closed keeps working on external displays: plug in a
dock or a monitor, close the lid, and the desktop carries on on the external
displays with the laptop's own panel off. Without an external display,
closing the lid does what the Power preferences say (sleep, by default).

## What happens

- **Lid closed, an external display connected:** app_server turns the
  built-in panel off and leaves it out of the desktop, as if it had been
  unplugged. Its windows move to the other displays; if it was the main
  display (with the Deskbar), another one takes over. power_daemon does not
  put the machine to sleep and does not turn the displays off.
- **Lid opened:** the panel comes back where it was in the arrangement,
  with its windows, and is the main display again if it was before.
- **External displays gone while the lid is closed** (unplugged, or the
  dock was): after 10 seconds without one (a dock that reconnects drops its
  monitors for a moment), the lid action applies, normally sleep.
- **Woken with the lid closed** (power button) while a display is connected,
  for example after plugging in a dock: the machine stays awake on it.
- **Booted with the lid closed** on a dock: app_server reads the lid when it
  starts, so the panel never lights up.

Changes made in the Screen preferences while the lid is closed are kept
(scale, resolution, a display turned on or off), but the places of the
displays and the main display are those of the whole arrangement, with the
panel in it: the closed-lid arrangement is only for the time being.

## Settings

Power preferences, *Lid*: **Keep working on external displays** (on by
default). Turned off, closing the lid sleeps (or turns the displays off) with
external displays connected, too. In `~/config/settings/system/power` it is
`lid_closed_external_display awake` or `same`. With *When the lid is
closed: Do nothing*, the panel is still turned off while an external display
is connected.

## Checking sleep with the lid closed

With the lid action set to sleep, start on battery with the dock and
external displays disconnected. Leave the lid closed past the delay in
Power preferences (`deep_sleep_minutes`, 30 by default). A setting of zero
disables the second stage. On a machine with Low Power S0 Idle, both stages
can use suspend to idle. The second stage also suspends devices that take
longer to resume.

After reopening the lid, check the timestamps in the system log.

```sh
grep -E 'power_daemon:|s2idle:|device_manager:.*(suspend|resume)' /var/log/syslog
```

On x86, look for a light sleep with flag `0x100` and the requested timeout
in milliseconds. If the lid stays closed, expect the timeout around the
configured delay, followed by the deeper sleep without the light flag.
The real-time clock can interrupt sleep to check the lid. Repeated events
from one alarm must count only the time actually elapsed.

If firmware misses the lid-open notification, the next alarm can still
wake the machine. The lid driver refreshes its cached state from `_LID` on
the first read after resume. To test this in a VM, change the switch to
open without signaling its ACPI event. In both stages, expect one wake at
the next check and no further sleep until the lid closes again.

On Intel machines with a supported ACPI Low Power Idle Table, compare
`SLP_S0 residency` with the time asleep in each stage. Zero ticks means
the counter did not advance. An absent measurement leaves residency
unknown. On Tiger Lake-U the kernel also logs idle time for the boot core
and the processor package. A core can spend almost the entire interval in
C7 while the package stays in C2 or C3.

On the ThinkPad X12 Detachable Gen 1, the package can reach PC10 while
the platform still records zero `SLP_S0` ticks. During deep sleep the PCI
bus puts the two unused Intel management functions at `00:16.0` and
`00:16.3` (Lenovo subsystem `17aa:508b`) in D3hot. Look for matching
`pci: unclaimed` D3 and D0 messages across sleep and wake. A function
with a driver or active resources is left alone. To disable this for
comparison, set `intel_mei_d3 false` in
`/boot/home/config/settings/kernel/drivers/suspend` before closing the lid.

If the log shows both D3 transitions and zero `SLP_S0` ticks, check the
package counters too. On the X12 the package can stay in PC8 for almost
the entire interval. Compare an undocked boot with a test after removing
the dock. Keep the power source, cover delay and sleep duration the same.
Check for AC adapter and USB connection changes around lid closure.
Those events can overlap the start of sleep.

Repeated lid checks can give user processes time to run even when the
network driver has put the radio to sleep. Check the wireless interface
between each pair of suspend and resume messages.

```sh
grep -E 's2idle:|iaxwifi200|restarting the interface' /var/log/syslog
```

With the Intel wireless driver, a link loss when the interface goes down
and reconnection after resume are expected. A forced interface restart
or a new association between the suspend hook and the driver's resume
means the radio woke early. The periodic checks in `net_server` use the
device manager's suspend generation to leave the interface down through
both sleep stages. The generation advances before the suspend hooks and
again after the resume hooks. A changed generation starts a fresh wait
for the link or DHCP lease, even if no check ran during the entire sleep.

To measure drain, subtract the remaining energy at wake from the energy
at entry and divide by the elapsed hours. Use watt-hours for energy to get
watts. Use readings taken on battery throughout the interval. If the
charger was just removed, wait for the gauge to report discharging before
taking the first reading. Record how much time the machine spent awake
between the samples. For a two-stage sleep, a reading at the transition
lets you compare each stage separately.
Check that the panel, keyboard, touch, network and audio work after wake.

## How it works

- `power_daemon` (`src/servers/power/power_policy.cpp`) tells app_server
  about the lid with `BPrivate::set_display_layout()` and a request holding
  only a `"lid closed"` bool, then looks at `get_display_layout()` for an
  enabled display that is not `"internal"`. While the lid is closed on
  external displays it checks again every 2 seconds.
- app_server (`DisplayLayout::ReadOutputs()`): with the lid closed, a
  connected built-in panel is reported as not connected (and `"lid closed"`)
  while another monitor is connected, so the arrangement, the window moves
  and the settings treat it like an unplugged monitor.
  `DisplayLayout::Store()` keeps the remembered places meanwhile.
- A built-in panel is an output the accelerant flags
  `B_DISPLAY_OUTPUT_INTERNAL` (amdgpu_kms: eDP, LVDS, DSI connectors), or one
  whose connector name starts with `eDP`, `LVDS` or `DSI`.
- Graphics drivers without display layouts (one monitor) are not affected:
  power_daemon cannot tell an external display there, and sleeps as before.

Logs: `power_daemon: lid closed on an external display, staying awake`,
`app_server: lid closed, built-in display off` in the syslog.
