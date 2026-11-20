External (not in-tree) modules for the nio host kernel. `cargo xtask host-kernel` builds exactly the ones listed in
`EXTERNAL_MODULES` (mothershipOS `xtask/src/boot.rs`), each `<name>.c` with its `<name>*.h`, into `extra/`; a file
here is not built just because it exists. They ship with the kernel in the boot image's initramfs. Our own drivers
are kernel patches (`../patches`, with Kconfig and the config fragment); work in progress lives in `../wip/` and is
never built.

None at present: the cameras for VMs use the kernel's `mship-vcam` (patch 0035).
