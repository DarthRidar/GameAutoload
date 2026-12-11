# GameAutoload - startet Payloads automatisch, sobald ein Spiel geoeffnet wird
#   export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
#   make          -> GameAutoload_v<Version>.elf
#   make deploy   -> per FTP in den Payload Manager kopieren (/data/pldmgr/payloads/GameAutoload/)
#   make test     -> direkt an den ELF-Loader senden (Port 9021)
#   make host     -> Testversion fuer Linux:
#                    GAMEAUTOLOAD_BASE=/tmp/ga GAMEAUTOLOAD_SANDBOX=/tmp/sb ./GameAutoload.host

PS5_HOST ?= 10.67.33.119
PS5_PORT ?= 9021
FTP_PORT ?= 2121
DEPLOY_DIR ?= /data/pldmgr/payloads/GameAutoload

VERSION := $(shell cat VERSION)
ELF := GameAutoload_v$(VERSION).elf
CFLAGS := -Wall -O2 -DPS5_BUILD -DVERSION=\"$(VERSION)\"

ifeq ($(filter host clean,$(MAKECMDGOALS)),)
  ifdef PS5_PAYLOAD_SDK
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
  else
    $(error PS5_PAYLOAD_SDK ist nicht gesetzt)
  endif
endif

.PHONY: all deploy test clean
all: $(ELF)

$(ELF): main.c ui.h VERSION
	$(CC) $(CFLAGS) -o $@ main.c -lpthread

# Kopiert die Payload samt Beschreibung in den Ordner des Payload Managers
# (ftpsrv muss auf der PS5 laufen, Port $(FTP_PORT)). Namensschema:
# <Name>_v<Version>.elf und <Name>_v<Version>.elf.json. Aeltere Versionen werden entfernt.
FTP := ftp://$(PS5_HOST):$(FTP_PORT)

deploy: $(ELF)
	python3 mkjson.py $(ELF) $(ELF)
	@for f in $$(curl -s "$(FTP)$(DEPLOY_DIR)/" | tr -d '\r' | awk '{print $$NF}' | grep -E '\.elf(\.json)?$$'); do \
	  curl -s "$(FTP)/" -Q "DELE $(DEPLOY_DIR)/$$f" >/dev/null && echo "  entfernt: $$f"; done; true
	curl -sS --ftp-create-dirs -T $(ELF) "$(FTP)$(DEPLOY_DIR)/$(ELF)"
	curl -sS -T $(ELF).json "$(FTP)$(DEPLOY_DIR)/$(ELF).json"
	@echo "  -> $(DEPLOY_DIR)/$(ELF) (+ .json)"

test: $(ELF)
	socat -t 2 FILE:$(ELF) TCP:$(PS5_HOST):$(PS5_PORT)

host: main.c ui.h VERSION
	cc -Wall -O2 -DVERSION=\"$(VERSION)\" -o GameAutoload.host main.c -lpthread

# ui.h wird aus ui.html erzeugt
ui.h: ui.html
	python3 mkui.py

clean:
	rm -f GameAutoload_v*.elf GameAutoload.host GameAutoload*.elf.json
