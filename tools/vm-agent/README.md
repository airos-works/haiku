# vm_agent tests

Tests of `vm_agent` (docs/airos/VM-AGENT.md) from the host, against an air/OS
virtual machine in QEMU whose ssh shell has `cliptool`
(`src/tests/servers/vm_agent`, jam target `cliptool`) in its PATH, its
desktop started (vm_agent runs with the desktop session).

| Script | Host side | Needs |
| --- | --- | --- |
| `vm_agent_test.py <socket dir> <ssh...>` | `spice_host.py`: the vdagent protocol and a WebDAV server, on QEMU socket chardevs | Python 3, Pillow |
| `spice_gtk_test.py spice://host:port <ssh...>` | spice-gtk and phodav, as virt-viewer uses them | spice-gtk's GObject bindings, an X server, xclip, Pillow |
| `vnc_clipboard_test.py host:port <ssh...>` | QEMU's `qemu-vdagent`, through its VNC server's extended clipboard | Python 3 |

`<ssh...>` is the command that runs a shell command in the guest, for example
`ssh -p 2263 user@127.0.0.1 'PATH=/boot/home/vmtest:$PATH;'`.

QEMU options for each:

```sh
# vm_agent_test.py: both ports on UNIX sockets in <socket dir>
-device virtio-serial-pci,id=vser
-chardev socket,id=agent,path=<dir>/agent.sock,server=on,wait=off
-device virtserialport,bus=vser.0,chardev=agent,name=com.redhat.spice.0
-chardev socket,id=dav,path=<dir>/webdav.sock,server=on,wait=off
-device virtserialport,bus=vser.0,chardev=dav,name=org.spice-space.webdav.0

# spice_gtk_test.py
-spice port=5964,addr=127.0.0.1,disable-ticketing=on
-device virtio-serial-pci,id=vser
-chardev spicevmc,id=vdagent,name=vdagent
-device virtserialport,bus=vser.0,chardev=vdagent,name=com.redhat.spice.0
-chardev spiceport,id=webdav,name=org.spice-space.webdav.0
-device virtserialport,bus=vser.0,chardev=webdav,name=org.spice-space.webdav.0

# vnc_clipboard_test.py
-vnc 127.0.0.1:63
-device virtio-serial-pci,id=vser
-chardev qemu-vdagent,id=vda,clipboard=on
-device virtserialport,bus=vser.0,chardev=vda,name=com.redhat.spice.0
```

On a Linux host without root, spice-gtk can come from the distribution's
packages unpacked with `apt-get download` and `dpkg -x` (libspice-client-glib,
libspice-client-gtk, libphodav, their gir1.2 bindings, xvfb, xclip) with
`LD_LIBRARY_PATH` and `GI_TYPELIB_PATH` pointing there. Xvfb then cannot
compile its keymap: it runs `/usr/bin/xkbcomp`, a path compiled into it.
