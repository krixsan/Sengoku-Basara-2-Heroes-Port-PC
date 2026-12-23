#ifndef PS2_PAD_H
#define PS2_PAD_H

#include <cstddef>
#include <cstdint>

class PSPadBackend
{
public:
    PSPadBackend() = default;
    ~PSPadBackend() = default;

    bool readState(int port, int slot, uint8_t *data, size_t size);
};

// Main-thread mouse look & wheel input pump (Raylib cursor APIs must not run on EE thread).
void ps2PumpHostMouseFrame();
void ps2ReleaseHostMouseCapture();

#endif
