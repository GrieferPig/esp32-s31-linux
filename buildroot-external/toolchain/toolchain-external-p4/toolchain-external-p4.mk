# SPDX-License-Identifier: BSD-2-Clause
TOOLCHAIN_EXTERNAL_P4_VERSION := $(or $(TOOLCHAIN_EXTERNAL_P4_VERSION),$(shell python3 -c "import json,urllib.request; rels=json.loads(urllib.request.urlopen('https://api.github.com/repos/GrieferPig/crosstool-NG-s31/releases?per_page=30',timeout=15).read()); print(next((r['tag_name'] for r in rels if r.get('tag_name','').startswith('esp32p4-linux-gcc-')), ''))" 2>/dev/null),esp32p4-linux-gcc-15.2.0-1)
TOOLCHAIN_EXTERNAL_P4_SITE = https://github.com/GrieferPig/crosstool-NG-s31/releases/download/$(TOOLCHAIN_EXTERNAL_P4_VERSION)
TOOLCHAIN_EXTERNAL_P4_SOURCE = riscv32-esp-p4-linux-musl.tar.xz
# This release contains bin/, lib/ and the sysroot directly at archive root.
TOOLCHAIN_EXTERNAL_P4_STRIP_COMPONENTS = 0

$(eval $(toolchain-external-package))
