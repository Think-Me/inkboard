Import("env")

# ESP32-C3 native USB-Serial-JTAG can go silent right after esptool's flasher stub
# starts ("Unable to verify flash chip connection (No serial data received)").
# Add --no-stub (a global esptool flag, so it must precede the write_flash subcommand)
# to let the ROM loader handle flashing directly instead.
flags = env["UPLOADERFLAGS"]
if "--no-stub" not in flags:
    try:
        flags.insert(flags.index("write_flash"), "--no-stub")
    except ValueError:
        flags.append("--no-stub")
