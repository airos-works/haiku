# The Apple Silicon lab

One M1 iMac, driven without anyone at it.

	build server (airos-build)      builds, runs tools/lab.sh
	   | ssh
	Raspberry Pi 4 (192.168.1.144)  next to the Mac, runs the m1n1 tools
	   | USB (A on the Pi, C on the Mac's Thunderbolt port by the power plug)
	M1 iMac                         also: Fedora Asahi Remix (192.168.1.100),
	                                a USB stick on the other port
	smart plug "Lab Power"          the reset button

- **Fedora** is installed next to macOS. It shows the hardware working, it
  builds m1n1 (which needs Rust), and it writes the USB stick.
- **m1n1 stage 2** on the Mac is our build: it waits 5 seconds for a host on
  USB at every start. If the Pi's catcher has the port open, m1n1 stays in
  proxy mode; otherwise Fedora starts.
- **The plug**: the Mac restarts by itself when power returns ("Start up
  automatically after a power failure", set once in macOS). Never shut the Mac
  down.

The lab's files are in `/mnt/HaikuWork/m1imac` on the build server:
`tools/lab.sh` (its header lists the commands), `tools/pi/` (what runs on the
Pi), `state/` (addresses, reference dumps of the device tree and of Linux'
view of the hardware).

## The loop

	jam -q haiku_loader.efi airos-apple-boot-archive   # in m1imac/build
	tools/lab.sh run        # bundle, reset the Mac, run as a hypervisor guest
	tools/lab.sh log 'xhci|PANIC'     # the guest's serial output
	tools/lab.sh sh 'listusb'         # a command in the guest's shell
	tools/lab.sh shot                 # the screen, read through the hypervisor
	tools/lab.sh native               # the same bundle without the hypervisor

A run takes about a minute to the desktop. `lab.sh stick` writes a new image
to the USB stick (through Fedora, two minutes); `lab.sh fedora` brings Fedora
back.

A native run has no console: the serial port needs special hardware to reach,
memory is cleared at restart, and there is no camera on the screen. What it
did is in the syslog on the stick: copy the stick back through Fedora and
read it with `bfs_shell`.

## Setting it up

`/mnt/Documents/AppleSiliconLab.txt` is what the owner did: macOS settings,
the Asahi installer, the Pi. What came after is in the m1n1 fork's `AGENTS.md`
and in `tools/lab.sh`.
