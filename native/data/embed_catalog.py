"""Regenerate the C++ catalog used when the executable has no data directory."""

from pathlib import Path


def main():
    native = Path(__file__).resolve().parents[1]
    document = (native / "data" / "devices.json").read_text(encoding="utf-8")
    chunks = []
    current = ""
    for line in document.splitlines(keepends=True):
        if len((current + line).encode("utf-8")) > 6000:
            chunks.append(current)
            current = ""
        current += line
    if current:
        chunks.append(current)

    header = (
        "#pragma once\n\n#include <string_view>\n\nnamespace pr {\n\n"
        "// Generated from native/data/devices.json by native/data/embed_catalog.py.\n"
        "inline constexpr std::string_view embedded_device_chunks[]{\n"
    )
    if ')periring"' in document:
        raise ValueError("The JSON contains the reserved C++ raw-string delimiter")
    header += ",\n".join(f'R"periring({chunk})periring"' for chunk in chunks)
    header += "\n};\n\n} // namespace pr\n"
    (native / "src" / "protocols" / "devices_embedded.h").write_text(header, encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
