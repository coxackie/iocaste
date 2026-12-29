# Iocaste

**A native GTK editor for Jupyter notebooks on Linux.** Open a local `.ipynb` file,
read equations and plots, edit cells or [export a PDF or HTML report](docs/OUTPUTS.md#export-a-report). You can
do all of this offline, without starting a kernel or a Jupyter server.

**[Build from source](#build-from-source)** · [Install for your user](docs/INSTALL.md#install-for-your-user) · [User guide](docs/GUIDE.md) · [Math and plots](docs/OUTPUTS.md) · [Tables](docs/OUTPUTS.md#native-tables)

![Iocaste showing the equation, Python code and saved plot for two damped oscillations. The orange curve fades faster than the blue one.](docs/oscillations.webp)

## Explore a notebook

Open [Damped oscillations](docs/oscillations.ipynb) and press **Ctrl+Shift+R**
to read the notebook without the code. Press it again to return to editing.
Use **Ctrl+Shift+S** to save your own copy.

To try the experiment, choose a local Python kernel with NumPy and Matplotlib.
Change `0.8` to `0.4` and press **Ctrl+Enter** in the code cell. How does the
orange curve change?

You can also [run Julia or R](docs/GUIDE.md#running-code), explore a plot
with [live controls](docs/OUTPUTS.md#live-controls) or [rotate a saved 3D surface](docs/OUTPUTS.md#interactive-3d-previews).
**Only run code and kernels you trust.** They run with your permissions.

## Build from source

Install [Cyllene](https://github.com/coxackie/cyllene) and the other
[desktop dependencies](docs/INSTALL.md#build-from-source) first. Then, from
the Iocaste source directory, try the example without installing Iocaste:

```sh
make
./build/iocaste docs/oscillations.ipynb
```

**0.1.0 beta.** Keep backups of your notebooks.
[Install and uninstall](docs/INSTALL.md#install-and-uninstall) · [Upgrading](docs/INSTALL.md#upgrading-from-an-older-build) · [Arch Linux](docs/INSTALL.md#arch-linux)

---

[Release notes](CHANGELOG.md) · [Shortcuts](docs/GUIDE.md#keyboard-shortcuts) · [Report an issue](docs/DEVELOPMENT.md#report-an-issue) · [Contributing](CONTRIBUTING.md)

**Use of AI:** Iocaste’s design, planning and implementation decisions are
human-led. AI tools are used extensively to write the code.

Copyright © 2026 Iocaste contributors. [GNU General Public License](LICENSE),
version 3 only. The BaKoMa fonts retain their [separate license](data/bakoma/LICENSE_BAKOMA).
