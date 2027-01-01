CC ?= cc
BUILD ?= build
VERSION := $(strip $(file <VERSION))
PREFIX ?= /usr/local
LIBDIR ?= $(PREFIX)/lib
DESTDIR ?=
BINDIR := $(DESTDIR)$(PREFIX)/bin
RENDERDIR := $(DESTDIR)$(LIBDIR)/iocaste
SHARE := $(DESTDIR)$(PREFIX)/share
APP_ID := io.github.coxackie.Iocaste
DOCDIR := $(SHARE)/doc/iocaste
DOCS := README.md CHANGELOG.md CONTRIBUTING.md
GUIDES := docs/GUIDE.md docs/INSTALL.md docs/OUTPUTS.md docs/DEVELOPMENT.md \
          docs/oscillations.ipynb docs/oscillations.webp docs/report.ipynb docs/slides.ipynb
SERVICE := $(SHARE)/dbus-1/services/$(APP_ID).service

PACKAGES := 'gio-2.0 >= 2.76' 'yyjson >= 0.13.0'
CPPFLAGS += -D_GNU_SOURCE -Isrc $(shell pkg-config --cflags $(PACKAGES))
CFLAGS ?= -O2 -g
CFLAGS += -std=c23 -Wall -Wextra -Wpedantic -Wformat=2 -MMD -MP
LDLIBS += $(shell pkg-config --libs $(PACKAGES))
ifneq ($(SANITIZE),)
CFLAGS += -fsanitize=$(SANITIZE) -fno-omit-frame-pointer
LDFLAGS += -fsanitize=$(SANITIZE)
endif

MODEL := $(BUILD)/notebook.o $(BUILD)/storage.o
CYLLENE := 'cyllene >= 0.1.0'
HTML := 'gumbo >= 0.14.1'
NETTLE := 'nettle >= 3.10'
GUI_PACKAGES := 'gio-2.0 >= 2.80' 'gtk4 >= 4.16' 'libadwaita-1 >= 1.8' gtksourceview-5 epoxy 'yyjson >= 0.13.0' $(CYLLENE) 'glycin-2 >= 2.0.1' glycin-gtk4-2 md4c $(HTML) $(NETTLE) 'cairo-pdf >= 1.16' pangocairo
GUI_API := -DGLIB_VERSION_MIN_REQUIRED=GLIB_VERSION_2_80 -DGLIB_VERSION_MAX_ALLOWED=GLIB_VERSION_2_80 \
           -DGDK_VERSION_MIN_REQUIRED=GDK_VERSION_4_16 -DGDK_VERSION_MAX_ALLOWED=GDK_VERSION_4_16 \
           -DADW_VERSION_MIN_REQUIRED=ADW_VERSION_1_8 -DADW_VERSION_MAX_ALLOWED=ADW_VERSION_1_8
GUI_FLAGS = $(GUI_API) $(shell pkg-config --cflags $(GUI_PACKAGES))
GUI_LIBS = $(shell pkg-config --libs $(GUI_PACKAGES)) -lm
TABLE := $(BUILD)/table.o $(BUILD)/table-html.o $(BUILD)/html.o
TABLE_TESTS := $(BUILD)/test-table $(BUILD)/test-table-html $(BUILD)/test-table-actions
GUI := $(BUILD)/html-view.o $(BUILD)/table-view.o $(BUILD)/resources.o $(BUILD)/window.o $(BUILD)/page.o $(BUILD)/commands.o $(BUILD)/editor.o $(BUILD)/cell-menu.o $(BUILD)/quick-bar.o $(BUILD)/assist.o $(BUILD)/execution.o \
       $(BUILD)/control.o $(BUILD)/range-control.o $(BUILD)/widgets.o $(BUILD)/table-actions.o \
       $(BUILD)/interaction.o $(BUILD)/presentation.o $(BUILD)/deck.o $(BUILD)/slide-settings.o $(BUILD)/slides.o $(BUILD)/report.o $(BUILD)/report-ui.o \
       $(BUILD)/report-media.o $(BUILD)/report-static.o $(BUILD)/pdf.o $(BUILD)/pdf-markdown.o $(BUILD)/pdf-table.o \
       $(BUILD)/find.o $(BUILD)/outline.o $(BUILD)/structure.o $(BUILD)/recovery.o $(BUILD)/draft.o $(BUILD)/displays.o \
       $(BUILD)/image.o $(BUILD)/animation.o $(BUILD)/viewer.o $(BUILD)/plot-export.o $(BUILD)/guides.o $(BUILD)/results.o $(BUILD)/markdown.o $(BUILD)/tex.o
MESH := $(BUILD)/mesh.o
RENDERER := $(BUILD)/iocaste-render/math
MATH_PACKAGES := lasem-0.6 fontconfig
FONTS := $(addprefix data/bakoma/,cmr10.ttf cmmi10.ttf cmex10.ttf cmsy10.ttf)
FONT_LICENSE := data/bakoma/LICENSE_BAKOMA
OUTPUT := $(BUILD)/output.o $(TABLE)
KERNEL ?= python3
APP := $(BUILD)/iocaste
CLI := $(BUILD)/iocaste-cli
TEST := $(BUILD)/test-notebook
DECK_TEST := $(BUILD)/test-deck
SLIDE_SETTINGS_TEST := $(BUILD)/test-slide-settings
GUI_TEST := $(BUILD)/test-gui
COPY_TEST := $(BUILD)/test-math-copy
RUN_TEST := $(BUILD)/test-run
GUI_TESTS := $(COPY_TEST) $(GUI_TEST) $(BUILD)/test-find $(BUILD)/test-outline $(BUILD)/test-structure $(BUILD)/test-cell-menu $(RUN_TEST) \
             $(BUILD)/test-reading $(BUILD)/test-slides $(BUILD)/test-rich-access $(BUILD)/test-residency $(BUILD)/test-workflow \
             $(BUILD)/test-navigation $(BUILD)/test-progress $(BUILD)/test-interaction $(BUILD)/test-presentation $(BUILD)/test-report $(BUILD)/test-tex \
             $(BUILD)/test-table-view
LIVE_TESTS := $(GUI_TEST)
ifeq ($(KERNEL),python3)
LIVE_TESTS += $(RUN_TEST) $(BUILD)/test-progress $(BUILD)/test-interaction
endif
OUTPUT_TEST := $(BUILD)/test-output
MESH_TEST := $(BUILD)/test-mesh
STATIC_TEST := $(BUILD)/test-report-static
DRAFT_TEST := $(BUILD)/test-draft
DISPLAY_TEST := $(BUILD)/test-displays

.PHONY: all headless install uninstall check check-gui check-live sanitize clean json-probe
.PHONY: check-cyllene check-version check-cli-version check-desktop-version FORCE
.PHONY: drivers check-roundtrip check-install check-recovery check-wayland check-desktop check-portal
all: $(APP) compile_flags.txt
headless: $(CLI)

# Private snapshots had higher version numbers but no public API marker.
check-cyllene:
	@pkg-config --print-errors --exists $(GUI_PACKAGES)
	@test "$$(pkg-config --variable=public_api cyllene)" = 0.1 || { \
		echo 'Iocaste requires public Cyllene (public_api=0.1 in cyllene.pc).' >&2; exit 1; }

VERSION_FLAG := '-DIOC_VERSION="$(VERSION)"'
ID_FLAG := '-DIOC_APP_ID="$(APP_ID)"'
compile_flags.txt: Makefile VERSION $(BUILD)/render-dir.h | check-cyllene
	@printf '%s\n' $(CPPFLAGS) -I$(BUILD) $(VERSION_FLAG) $(ID_FLAG) -DIOC_DESKTOP $(GUI_API) $(shell pkg-config --cflags $(GUI_PACKAGES) $(MATH_PACKAGES)) $(filter -std=%,$(CFLAGS)) > $@

$(BUILD):
	mkdir -p $@

$(BUILD)/%.o: src/%.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(BUILD)/test-%.o: tests/test-%.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(BUILD)/cli.o: src/main.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

DESKTOP_OBJECTS := $(BUILD)/main.o $(filter-out $(BUILD)/deck.o $(BUILD)/slide-settings.o $(BUILD)/table-actions.o $(BUILD)/draft.o $(BUILD)/displays.o $(BUILD)/report-static.o,$(GUI)) $(BUILD)/test-table-live.o \
                   $(addsuffix .o,$(GUI_TESTS)) $(BUILD)/test-control.o $(BUILD)/test-range-control.o $(BUILD)/m10-lifetime.o
$(DESKTOP_OBJECTS): | check-cyllene
$(DESKTOP_OBJECTS): CPPFLAGS += -DIOC_DESKTOP $(GUI_FLAGS)
VERSION_OBJECTS := $(BUILD)/main.o $(BUILD)/cli.o $(BUILD)/window.o $(BUILD)/test-gui.o $(BUILD)/m10-lifetime.o
$(VERSION_OBJECTS): Makefile VERSION
$(VERSION_OBJECTS): CPPFLAGS += $(VERSION_FLAG)
$(BUILD)/main.o $(BUILD)/test-gui.o $(BUILD)/m10-lifetime.o: CPPFLAGS += $(ID_FLAG)

$(BUILD)/resources.c: data/iocaste.gresource.xml data/$(APP_ID).metainfo.xml data/$(APP_ID).svg $(FONT_LICENSE) | $(BUILD)
	glib-compile-resources --sourcedir=data --generate-source --target=$@ $<

$(BUILD)/resources.o: $(BUILD)/resources.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -Wno-overlength-strings -c $< -o $@

# Track LIBDIR changes even when make install reuses an existing build. Never
# resolve host symlinks or bake the packaging root into the executable.
$(BUILD)/render-dir.h: FORCE | $(BUILD)
	@dir=$$(realpath -ms --relative-to="$(PREFIX)/bin" "$(LIBDIR)/iocaste") && \
		printf '#define IOC_RENDER_DIR "%s"\n' "$$dir" > $@.tmp
	@cmp -s $@.tmp $@ || mv $@.tmp $@
	@rm -f $@.tmp

$(BUILD)/tex.o: $(BUILD)/render-dir.h
$(BUILD)/tex.o: CPPFLAGS += -I$(BUILD)

$(RENDERER): src/render-tex.c src/tex-format.h $(FONTS) $(FONT_LICENSE) Makefile | $(BUILD)
	@pkg-config --print-errors --exists $(MATH_PACKAGES)
	mkdir -p $(@D)/fonts
	cp $(FONTS) $(FONT_LICENSE) $(@D)/fonts/
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(shell pkg-config --cflags --libs $(MATH_PACKAGES))

$(APP): $(BUILD)/main.o $(GUI) $(MODEL) $(OUTPUT) $(MESH) | $(RENDERER)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS) $(GUI_LIBS)

$(BUILD)/test-tex: private LDFLAGS += -Wl,--wrap=g_subprocess_launcher_spawn
$(BUILD)/test-presentation: private LDFLAGS += -Wl,--wrap=cairo_pdf_surface_create_for_stream
$(GUI_TESTS) $(BUILD)/test-table-live: $(BUILD)/%: $(BUILD)/%.o $(GUI) $(MODEL) $(OUTPUT) $(MESH) | $(RENDERER)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS) $(GUI_LIBS)

$(BUILD)/test-control $(BUILD)/test-range-control: $(BUILD)/%: $(BUILD)/%.o $(BUILD)/control.o $(BUILD)/range-control.o
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS) $(GUI_LIBS)

# The opt-in lifetime probe includes widgets.c to inspect the private registry.

$(BUILD)/m10-lifetime.o: tests/m10-lifetime.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@
$(BUILD)/m10-lifetime: $(BUILD)/m10-lifetime.o $(filter-out $(BUILD)/widgets.o,$(GUI)) $(MODEL) $(OUTPUT) $(MESH) | $(RENDERER)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS) $(GUI_LIBS)

check-version: check-cli-version check-desktop-version
check-cli-version: $(CLI)
check-desktop-version: $(APP)
check-cli-version check-desktop-version: | $(BUILD)/install
	$(BUILD)/install --check-version $<

# Test-only tools. Resolve compositor and accessibility dependencies only
# when their opt-in targets are requested, never for a normal build.
DRIVERS := $(addprefix $(BUILD)/,broadway control-pointer roundtrip install w5-run n8-desktop n8-wayland m10-gtk portal benchmark)
X_PACKAGES := x11 xau
A11Y_PACKAGES := $(X_PACKAGES) xtst atspi-2 dbus-1 cairo
drivers: $(DRIVERS)
$(BUILD)/n8-wayland $(BUILD)/m10-gtk: private EXTRA := $(X_PACKAGES)
$(BUILD)/portal: private EXTRA := $(X_PACKAGES) xtst
$(BUILD)/benchmark: private EXTRA := $(X_PACKAGES) cairo
$(DRIVERS): $(BUILD)/%: tests/%.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS) $(if $(EXTRA),$(shell pkg-config --cflags --libs $(EXTRA)))

$(BUILD)/n8-ui.o $(BUILD)/n8-checks.o: $(BUILD)/%.o: tests/%.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(shell pkg-config --cflags $(A11Y_PACKAGES)) -c $< -o $@
$(BUILD)/n8-checks: $(BUILD)/n8-checks.o $(BUILD)/n8-ui.o
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS) $(shell pkg-config --libs $(A11Y_PACKAGES)) -lm
$(BUILD)/w5-recovery.o: tests/w5-recovery.c | $(BUILD) check-cyllene
	$(CC) $(CPPFLAGS) $(GUI_FLAGS) $(CFLAGS) -c $< -o $@
$(BUILD)/test-w5-recovery: $(BUILD)/w5-recovery.o $(BUILD)/main.o $(GUI) $(MODEL) $(OUTPUT) $(MESH) | $(RENDERER)
	$(CC) $(LDFLAGS) -Wl,--wrap=renameat2 -o $@ $^ $(LDLIBS) $(GUI_LIBS)

$(BUILD)/test-control $(BUILD)/test-range-control $(BUILD)/test-structure $(BUILD)/test-table-view $(BUILD)/test-cell-menu: | $(BUILD)/control-pointer
$(GUI_TESTS) $(BUILD)/test-control $(BUILD)/test-range-control $(BUILD)/test-table-live $(BUILD)/m10-lifetime: | $(BUILD)/broadway
$(BUILD)/w5-run: | $(BUILD)/test-w5-recovery
$(BUILD)/n8-desktop: | $(BUILD)/n8-checks $(APP)
$(BUILD)/n8-wayland: | $(addprefix $(BUILD)/test-,reading rich-access residency navigation find outline presentation slides)
$(BUILD)/benchmark $(BUILD)/portal $(BUILD)/m10-gtk: | $(GUI_TEST)

check-roundtrip: $(BUILD)/roundtrip $(CLI)
	$< $(CLI)
check-install: $(BUILD)/install
	$<
check-recovery: $(BUILD)/w5-run
	$< --seconds 5
check-wayland: $(BUILD)/n8-wayland
	$<
check-desktop: $(BUILD)/n8-desktop
	$< --reading
check-portal: $(BUILD)/portal
	$<

# GLib -p selects direct children only. Give the timed storage groups their
# own Broadway processes rather than sharing one deadline with editing tests.
check-gui: $(BUILD)/test-control $(BUILD)/test-range-control $(GUI_TESTS) | check-desktop-version
	set -e; for group in /gui /gui/save /gui/recovery; do $(BUILD)/broadway $(GUI_TEST) -p "$$group"; done
	set -e; for test in $(filter-out $(GUI_TEST),$^); do $(BUILD)/broadway "$$test"; done
	IOC_CELL_POINTER=1 $(BUILD)/broadway $(BUILD)/test-structure -p /structure/pointer
	IOC_CELL_POINTER=1 $(BUILD)/broadway $(BUILD)/test-cell-menu -p /commands/keys

check-live: $(LIVE_TESTS)
	set -e; for test in $^; do $(BUILD)/broadway --live '$(KERNEL)' "$$test"; done

$(CLI): $(BUILD)/cli.o $(MODEL)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(SLIDE_SETTINGS_TEST): $(BUILD)/test-slide-settings.o $(BUILD)/slide-settings.o
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(DECK_TEST): $(BUILD)/test-deck.o $(BUILD)/deck.o $(MODEL)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(TEST): $(BUILD)/test-notebook.o $(MODEL)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/displays.o: private CPPFLAGS += $(shell pkg-config --cflags $(NETTLE))
$(DISPLAY_TEST): private LDLIBS += $(shell pkg-config --libs $(NETTLE))
$(BUILD)/html.o: private CPPFLAGS += $(shell pkg-config --cflags $(HTML))
$(OUTPUT_TEST) $(DISPLAY_TEST) $(TABLE_TESTS): private LDLIBS += $(shell pkg-config --libs $(HTML))

$(OUTPUT_TEST): $(BUILD)/test-output.o $(OUTPUT)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(STATIC_TEST): $(BUILD)/test-report-static.o $(BUILD)/report-static.o
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(MESH_TEST): $(BUILD)/test-mesh.o $(MESH)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS) -lm

$(DRAFT_TEST): $(BUILD)/test-draft.o $(BUILD)/draft.o
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(DISPLAY_TEST): $(BUILD)/test-displays.o $(BUILD)/displays.o $(OUTPUT) $(MODEL)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(TABLE_TESTS): $(BUILD)/%: $(BUILD)/%.o $(TABLE) $(BUILD)/table-actions.o
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

check: $(TEST) $(DECK_TEST) $(SLIDE_SETTINGS_TEST) $(OUTPUT_TEST) $(MESH_TEST) $(DRAFT_TEST) $(DISPLAY_TEST) $(TABLE_TESTS) $(STATIC_TEST) check-cli-version
	$(STATIC_TEST)
	set -e; for test in $(TABLE_TESTS); do "$$test"; done
	$(TEST)
	$(DECK_TEST)
	$(SLIDE_SETTINGS_TEST)
	$(DRAFT_TEST)
	$(DISPLAY_TEST)
	$(OUTPUT_TEST)
	$(MESH_TEST)
	$(CLI) inspect tests/fixtures/three-results.ipynb

sanitize:
	$(MAKE) BUILD=build/sanitize SANITIZE=address,undefined check

# json-c is only used for the optional I0 comparison.
json-probe: $(BUILD)/json-probe

$(BUILD)/json-probe: tests/json-probe.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS) $(shell pkg-config --cflags --libs json-c)

# Standalone M2.5-B decoder probe; no GTK or application objects.
$(BUILD)/animation-probe: PACKAGES := gio-2.0 'glycin-2 >= 2.0.1'
$(BUILD)/animation-probe: tests/animation-probe.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

install: $(APP)
	install -Dm755 $(APP) "$(BINDIR)/iocaste"
	install -Dm755 $(RENDERER) "$(RENDERDIR)/math"
	install -Dm644 -t "$(RENDERDIR)/fonts" $(FONTS)
	install -Dm644 -t "$(SHARE)/licenses/iocaste" LICENSE $(FONT_LICENSE)
	install -Dm644 -t "$(SHARE)/applications" data/$(APP_ID).desktop
	install -Dm644 -t "$(SHARE)/icons/hicolor/scalable/apps" data/$(APP_ID).svg
	install -Dm644 -t "$(SHARE)/icons/hicolor/symbolic/apps" data/$(APP_ID)-symbolic.svg
	install -Dm644 -t "$(SHARE)/metainfo" data/$(APP_ID).metainfo.xml
	install -d "$(SHARE)/dbus-1/services"
	printf '%s\n' '[D-BUS Service]' 'Name=$(APP_ID)' 'Exec="$(PREFIX)/bin/iocaste" --gapplication-service' > "$(SERVICE)"
	chmod 644 "$(SERVICE)"
	install -Dm644 -t "$(DOCDIR)" $(DOCS)
	install -Dm644 -t "$(DOCDIR)/docs" $(GUIDES)
	install -Dm644 -t "$(DOCDIR)/packaging" packaging/README.md
	ln -sfn ../../licenses/iocaste/LICENSE "$(DOCDIR)/LICENSE"
	install -d "$(DOCDIR)/data/bakoma"
	ln -sfn ../../../../licenses/iocaste/LICENSE_BAKOMA "$(DOCDIR)/data/bakoma/LICENSE_BAKOMA"

uninstall:
	rm -f "$(BINDIR)/iocaste" "$(RENDERDIR)/math" $(addprefix "$(RENDERDIR)/fonts/",$(notdir $(FONTS)))
	rm -f "$(SHARE)/applications/$(APP_ID).desktop" "$(SHARE)/icons/hicolor/scalable/apps/$(APP_ID).svg"
	rm -f "$(SHARE)/licenses/iocaste/LICENSE" "$(SHARE)/licenses/iocaste/$(notdir $(FONT_LICENSE))"
	rm -f "$(SHARE)/icons/hicolor/symbolic/apps/$(APP_ID)-symbolic.svg" "$(SHARE)/metainfo/$(APP_ID).metainfo.xml" "$(SERVICE)"
	rm -f $(addprefix "$(DOCDIR)/",$(DOCS) $(GUIDES) packaging/README.md LICENSE data/bakoma/LICENSE_BAKOMA)
	-rmdir --ignore-fail-on-non-empty "$(RENDERDIR)/fonts" "$(RENDERDIR)" \
		"$(SHARE)/licenses/iocaste" "$(DOCDIR)/packaging" "$(DOCDIR)/docs" "$(DOCDIR)/data/bakoma" "$(DOCDIR)/data" "$(DOCDIR)"

clean:
	rm -rf build compile_flags.txt

-include $(addsuffix .d,$(DRIVERS)) $(BUILD)/n8-ui.d $(BUILD)/n8-checks.d $(BUILD)/w5-recovery.d
-include $(addsuffix .d,$(TABLE_TESTS)) $(BUILD)/test-table-live.d $(STATIC_TEST).d
-include $(BUILD)/m10-lifetime.d $(DRAFT_TEST).d $(DISPLAY_TEST).d $(MODEL:.o=.d) $(GUI:.o=.d) $(OUTPUT:.o=.d) $(BUILD)/main.d $(BUILD)/cli.d \
         $(BUILD)/test-notebook.d $(DECK_TEST).d $(SLIDE_SETTINGS_TEST).d $(addsuffix .d,$(GUI_TESTS)) $(BUILD)/test-control.d $(BUILD)/test-range-control.d $(BUILD)/test-output.d $(BUILD)/mesh.d $(BUILD)/test-mesh.d

DIST_NAME := iocaste
include packaging/release.mk
