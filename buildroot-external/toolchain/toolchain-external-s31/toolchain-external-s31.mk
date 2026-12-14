# SPDX-License-Identifier: BSD-2-Clause
TOOLCHAIN_EXTERNAL_S31_VERSION := $(or $(TOOLCHAIN_EXTERNAL_S31_VERSION),$(shell python3 -c "import json,urllib.request; rels=json.loads(urllib.request.urlopen('https://api.github.com/repos/GrieferPig/crosstool-NG-s31/releases?per_page=30',timeout=15).read()); print(next((r['tag_name'] for r in rels if r.get('tag_name','').startswith('esp32s31-linux-gcc-')), ''))" 2>/dev/null),esp32s31-linux-gcc-15.2.0-5)
TOOLCHAIN_EXTERNAL_S31_SITE = https://github.com/GrieferPig/crosstool-NG-s31/releases/download/$(TOOLCHAIN_EXTERNAL_S31_VERSION)
TOOLCHAIN_EXTERNAL_S31_SOURCE = riscv32-esp-linux-musl.tar.xz
# This release contains bin/, lib/ and the sysroot directly at archive root.
TOOLCHAIN_EXTERNAL_S31_STRIP_COMPONENTS = 0

$(eval $(toolchain-external-package))
