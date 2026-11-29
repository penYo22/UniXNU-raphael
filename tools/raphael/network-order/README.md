# Wi-Fi Network Order Repair

The port can configure USB Ethernet as its primary IPv4 service even after
Wi-Fi obtains a working DHCP lease. Without host-side Internet forwarding,
requests then time out on the USB path. The helper moves the existing en0
service to the first position through SystemConfiguration, preserving all
other services and their relative order. It does not change DHCP, DNS,
credentials, location permission, or coordinates.

Build on macOS with Xcode command-line tools, or Linux with clang and ld64.lld:

```sh
sh tools/raphael/network-order/build.sh /tmp/raphael-network-order
```

On the phone, run as root without arguments to inspect the configured service
order. Back up `/private/var/preferences/SystemConfiguration/preferences.plist`
before applying the change:

```sh
/private/var/tmp/raphael-network-order
/private/var/tmp/raphael-network-order --apply
```

The helper prints the original service identifiers before changing anything,
refuses multiple en0 entries, takes the SCPreferences lock, and exits after
at most 15 seconds. If en0 is already first it makes no changes. A successful
commit is persistent configuration; runtime routing and DNS must still be
checked after apply. This tool does not implement GNSS or fix Safari startup.

On the test device, two rounds of HTTP and HTTPS requests returned 200 after
repair, while USB SSH remained available. Weather location and reboot behavior
remain unverified.
