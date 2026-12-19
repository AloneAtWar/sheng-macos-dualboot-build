# sheng-macos-dualboot-build

Temporary clean-room CI repository to build **UniXNU macOS 27.3 (`26C5035r`)** for **Xiaomi Pad 6S Pro 12.4 (`sheng`, 16 GiB RAM / 1 TB UFS)** targeting a dedicated `macos` GPT partition (`256 GiB`, `data_gib = 230`) while leaving HyperOS `userdata` untouched.

- Contains **no** device serials, CPUIDs, passwords, keys, or proprietary binaries.
- All build outputs are encrypted on the runner using `age` (`UNIXNU_ARTIFACT_RECIPIENT`) and uploaded to a Draft Release.
