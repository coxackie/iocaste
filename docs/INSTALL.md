# Installing Iocaste

[Iocaste](../README.md) · [Build](#build-from-source) · [Install and uninstall](#install-and-uninstall) · [Upgrading](#upgrading-from-an-older-build) · [User guide](GUIDE.md)

## Build from source

From the source root (the directory containing `VERSION`), use a C23 compiler, GNU Make, GNU coreutils, pkg-config and the development files for GLib/GIO ≥ 2.76 and yyjson ≥ 0.13.0. Storage uses Linux `renameat2`.

- **Desktop:** GLib ≥ 2.80 (including `glib-compile-resources` at build time), GTK ≥ 4.16, libadwaita ≥ 1.8, GtkSourceView 5, Graphene, Pango with PangoCairo, Cairo ≥ 1.16 with PDF support (`pangocairo` and `cairo-pdf` in pkg-config), libepoxy, md4c, Nettle ≥ 3.10 (`nettle`), [Gumbo ≥ 0.14.1](https://github.com/gumbo-parser/gumbo-parser) (`gumbo` in pkg-config, `gumbo-parser` on Arch), Glycin ≥ 2.0.1 with its GTK4 bridge and image loaders, Lasem 0.6, Fontconfig and **public Cyllene ≥ 0.1.0**. Bubblewrap and working user namespaces are needed for isolated previews. The math sandbox expects `/usr/bin/bwrap` and a Linux `/usr/lib` layout.
- **Headless only:** `make headless` builds `build/iocaste-cli` with GLib/GIO and yyjson. `make check` also needs Gumbo and Nettle for the offline output and display tests. Neither needs GTK, Cyllene, a display or a kernel.

For the desktop, **install Cyllene first**, even if you only read notebooks. Building it alone is not enough: `cyllene.pc` points to the installation prefix. If building both from source, check [Cyllene’s build requirements](https://github.com/coxackie/cyllene/blob/main/docs/GUIDE.md#build-and-check) too.

In addition to the minimum release version, Iocaste requires the exact marker **`public_api=0.1`** in `cyllene.pc`. A higher-numbered private snapshot is not a substitute. If using a separate prefix, put its pkg-config directory first in `PKG_CONFIG_PATH` and make the matching shared library available to the runtime loader. Use a fresh `BUILD` directory when switching dependencies.

To install both projects under `~/.local`, follow [Install for your user](#install-for-your-user) below. If Cyllene is already on the system, check the selected version and try the desktop without installing Iocaste:

```sh
pkg-config --modversion cyllene
pkg-config --variable=public_api cyllene   # must print 0.1
make -j4
build/iocaste --version                   # Iocaste 0.2.0
make check-version                        # both executables, no display
```

## Install and uninstall

If you’re replacing a previous build, [check the upgrade steps](#upgrading-from-an-older-build) first.

`make install` installs the desktop executable (including its offline commands), launcher, D-Bus activation service, purple notebook icon, symbolic icon, AppStream metadata, documentation, math helper, four private fonts and both license notices. The separate `iocaste-cli` is a build-tree tool. The defaults are `PREFIX=/usr/local` and `LIBDIR=$(PREFIX)/lib`.

### Install for your user

With the [build dependencies](#build-from-source) in place, you can install both projects without `sudo`. If you already have a compatible system Cyllene, skip straight to step 2.

**1. In the Cyllene source directory**, install the library and tell this shell where to find it:

```sh
make PREFIX="$HOME/.local" install
export PATH="$HOME/.local/bin:$PATH"
export PKG_CONFIG_PATH="$HOME/.local/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
export LD_LIBRARY_PATH="$HOME/.local/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
```

**2. In the Iocaste source directory**, using the same shell, check the API, install and launch:

```sh
pkg-config --variable=public_api cyllene   # must print 0.1
make PREFIX="$HOME/.local" install
"$HOME/.local/bin/iocaste" --version
"$HOME/.local/bin/iocaste" docs/oscillations.ipynb
```

`PKG_CONFIG_PATH` is for building. If you installed Cyllene in step 1, repeat the `LD_LIBRARY_PATH` export in each new shell before launching Iocaste. Shell exports do not configure D-Bus activation. If the desktop launcher cannot find the library, close all Iocaste windows and start the executable from the configured shell.

The guides, screenshot and example notebook are under `PREFIX/share/doc/iocaste/docs/`. Open `oscillations.ipynb` from there and use **Save As** to make a writable copy. Both license notices are under `PREFIX/share/licenses/iocaste/`.

To remove **this manual installation** later, run `make PREFIX="$HOME/.local" uninstall` from the same source tree. Uninstall leaves notebooks and recovery drafts alone. For a package-managed installation, use the package manager instead.

### Desktop integration and staging

Keep `PREFIX/bin` on the desktop session’s `PATH` and `PREFIX/share` in its data search path. If your kernels depend on shell-only environment settings, close Iocaste first and start it from that shell instead. The executable locates `LIBDIR/iocaste/math` and `fonts/` relative to its own location. Keep them together. Use the same absolute `PREFIX` and `LIBDIR` for build, install and uninstall. `DESTDIR` prepends a staging root only; it is not a runtime setting. For example, to inspect a staged tree without writing to `/usr`:

```sh
make PREFIX=/usr LIBDIR=/usr/lib64 DESTDIR="$PWD/stage" install
make PREFIX=/usr LIBDIR=/usr/lib64 DESTDIR="$PWD/stage" uninstall
```

### Arch Linux

Install `base-devel`, `git` and the [cyllene AUR package](https://aur.archlinux.org/packages/cyllene) first. `makepkg` doesn’t fetch AUR dependencies. `cyllene-public-api=0.1` is a capability of `cyllene`, not a separate package. Don’t mix manual and package installations in the same prefix.

For a fresh install, clone the [iocaste AUR recipe](https://aur.archlinux.org/packages/iocaste):

```sh
git clone https://aur.archlinux.org/iocaste.git
cd iocaste
```

Review the `PKGBUILD` and accompanying files. If you trust them, run `makepkg -si` as a regular user.

To **run** [Damped oscillations](oscillations.ipynb), install `python-ipykernel`, `python-numpy` and `python-matplotlib`. You can read the saved results without them.

### Upgrading from an older build

**Save your work and close all Iocaste windows before upgrading.** Upgrading from **0.1.x** to **0.2.0** keeps the same desktop ID, notebook format and [recovery draft location](GUIDE.md#saving-and-recovery). You don’t need to convert notebooks or register kernels again.

- **Package install:** Let the package manager replace the old package. On Arch, review the [updated recipe](#arch-linux) and check that `pkgver` is `0.2.0` before building. Don’t run `make uninstall` or delete package-owned files by hand.
- **Manual install:** Build from the new source tree and run `make install` with the same `PREFIX` and `LIBDIR`. The [build dependencies](#build-from-source) haven’t changed since Iocaste 0.1.1. If upgrading from 0.1.0, check Gumbo ≥ 0.14.1, Nettle ≥ 3.10 and Cairo with PDF support.

Iocaste and Cyllene have independent versions. Keep your existing public Cyllene if it meets the requirements above. Cyllene 0.1.1 includes kernel startup and shutdown fixes.

#### Switching from a private build

The desktop ID changed from `org.iocaste.Notebook` to `io.github.coxackie.Iocaste` for the first public beta. The desktop can treat the two builds as separate apps.

- **Private Arch builds:** Use a fresh `PKGDEST`: a private package can have the same filename as `0.1.0-1`. Higher private versions won’t upgrade automatically. If a private Iocaste requires `cyllene>=0.7.0`, replace the two packages together or remove that Iocaste before replacing Cyllene.
- **Manual install:** Before installing over the same prefix, run `make uninstall` from the **old** source tree with its original `PREFIX` and `LIBDIR`. Don’t run it after installing the new build: it can remove files they share. The new uninstaller won’t remove the old launcher and icon. If the old uninstaller is unavailable, remove `org.iocaste.Notebook.desktop` and `org.iocaste.Notebook.svg` only if you’ve confirmed they belong to your manual installation.
- **Desktop shortcuts:** If a pinned launcher stops working, unpin it and pin the new Iocaste entry. If `.ipynb` files still point to the old entry, choose the new one in your file manager’s **Open With** settings.

The desktop ID identifies the application, not the kernel. It does not change the kernelspec ID saved in a notebook. See [Running code](GUIDE.md#running-code) if a saved kernel is unavailable.
