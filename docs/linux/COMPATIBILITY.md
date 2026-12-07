# Linux compatibility

Upstream: SA:COOP v0.3.5 (a2a8e5b)

## Validated environment
- CachyOS x86_64
- Wine 11.23
- KDE Plasma Wayland
- AMD Ryzen 5 5600GT
- AMD Radeon RX 6600
- WineD3D without DXVK

## Validated functionality
- Client startup and ASI loading
- Menu and graphical overlay
- Automatic server startup
- Two local clients connected
- World save transfer
- Vehicle and pedestrian replication
- Animation and object replication
- Profile persistence and disconnection

## Known installation issue
An existing ASI loader must not be renamed to vorbisHooked.dll.
The original loader successfully loads coop.asi under Wine.

## Pending validation
- Internet connectivity
- Windows interoperability
- Full campaign synchronization
- Voice communication
