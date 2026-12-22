"""V7. Run in the offline IDF container with a git archive of firmware and dsp."""
import base64
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tarfile

BOARDS = {
    "cardputer_adv": ("RoomToneANC-Cardputer-ADV.bin", "cardputer_adv_run_muted", "adv"),
    "atoms3r_v1b_a166": ("RoomToneANC-AtomS3R-A166.bin", "a166_run_muted", "a16"),
    "cardputer_adv_launcher": ("RoomToneANC-Cardputer-ADV-Launcher.bin", "cardputer_adv_run_muted", "lnc"),
}
MIN_FREE = 128 * 1024
SLOT = 0x3f0000
LAUNCHER = "cardputer_adv_launcher"
INTEGRATED = "_integrated"
for target, (filename, symbol, prefix) in list(BOARDS.items()):
    BOARDS[target + INTEGRATED] = (filename.replace(".bin", "-Integrated.bin"), symbol, prefix.upper())


def require(ok, message):
    if not ok:
        raise ValueError(message)


def version(board, commit):
    # Lossless representation in the 31 usable bytes of esp_app_desc_t.version.
    return BOARDS[board][2] + "-" + base64.urlsafe_b64encode(bytes.fromhex(commit)).decode().rstrip("=")


def configure(commit, board):
    target = board.removesuffix(INTEGRATED)
    variant = ["-D", "ROOMTONE_VARIANT=launcher"] if target == LAUNCHER else []
    if target != board:
        variant.extend(["-D", "ROOMTONE_INTEGRATED=ON", "-D", "ROOMTONE_LOCAL_IO=1"])
    hardware = target.removesuffix("_launcher")
    subprocess.run(["idf.py", "-D", f"ROOMTONE_BOARD={hardware}", *variant, "-D",
                    f"PROJECT_VER={version(board, commit)}", "build"],
                   cwd=Path(board, "firmware"), check=True)


def match(pattern, text):
    values = re.findall(pattern, text, re.MULTILINE)
    require(len(values) == 1, f"expected one match: {pattern}")
    return values[0]


def memory(board, firmware, config, link, integrated):
    start, capacity = map(lambda s: int(s, 16), match(
        r"^dram0_0_seg +(0x[0-9a-f]+) +(0x[0-9a-f]+) +rw *$", link))
    heap = int(match(r"^ +(0x[0-9a-f]+) +_heap_low_start = ABSOLUTE \(\.\)$", link), 16)
    static = heap - start
    require(0 < static <= capacity, "invalid DRAM layout")
    stacks = (config["ESP_MAIN_TASK_STACK_SIZE"] + config["ESP_TIMER_TASK_STACK_SIZE"]
              + config["FREERTOS_TIMER_TASK_STACK_DEPTH"] + config["ESP_SYSTEM_EVENT_TASK_STACK_SIZE"]
              + config["FREERTOS_NUMBER_OF_CORES"] *
              (config["FREERTOS_IDLE_TASK_STACKSIZE"] + config["ESP_IPC_TASK_STACK_SIZE"]))
    transport = (firmware / "main/transport.h").read_text()
    frames = int(match(r"using Block = std::array<float, (\d+)>;", (firmware / "audio/duplex.h").read_text()))
    count = int(match(r"constexpr unsigned descriptors = (\d+);", transport))
    for setting in ("config.dma_desc_num = descriptors;", "config.dma_frame_num = input_.size();",
                    "I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO"):
        require(setting in transport, "review DMA geometry: " + setting)
    dma = 2 * count * frames * 2 * 4
    # The DSP worker includes Tracker::analyze's window and spectrum.
    # Keep the independent protection stack available even if DSP stalls.
    audio_stack = 24 * 1024
    protection_stack = 8 * 1024
    # ADV display and SD consumers must be able to stall independently.
    diagnostic_stacks = 2 * 4096 if board == "cardputer_adv" else 0
    web_stack = 12288 + (6144 if integrated else 0)  # HTTPS + local station owner
    # Internal heap allowance for both handoffs, task/queue control blocks and alignment.
    scheduler_heap = 8192 if integrated else 0
    # Local panel tasks (#46): keyboard 4096 + LCD 6144, only when ROOMTONE_LOCAL_IO=1.
    panel_stacks = 4096 + 6144 if integrated else 0
    free = (capacity - web_stack - static - stacks - audio_stack - protection_stack
            - diagnostic_stacks - dma - scheduler_heap - panel_stacks)
    return dict(dram=capacity, web_stack=web_stack, static=static, system_stacks=stacks, audio_stack=audio_stack,
                protection_stack=protection_stack, diagnostic_stacks=diagnostic_stacks,
                dma=dma, scheduler_heap=scheduler_heap, panel_stacks=panel_stacks, remaining=free,
                reserve=MIN_FREE, margin=free - MIN_FREE)


def layout(board, build, config):
    size = (build / "roomtone.bin").stat().st_size
    require(config["ESPTOOLPY_FLASHSIZE"] == "8MB", "wrong flash size")
    if board == LAUNCHER:
        require(not config.get("BOOTLOADER_APP_ROLLBACK_ENABLE"), "unexpected rollback")
        return dict(variant="launcher", purpose="app-only", launcher="3.1.0",
                    minimum=(size + 65535) & ~65535, available="UNVERIFIED", margin="UNVERIFIED")
    require(config["BOOTLOADER_APP_ROLLBACK_ENABLE"] and config["PARTITION_TABLE_CUSTOM"],
            "missing rollback layout")
    require(0 < size <= SLOT, "oversized application")
    files = {"0x0": "bootloader/bootloader.bin", "0x8000": "partition_table/partition-table.bin",
             "0xd000": "ota_data_initial.bin", "0x10000": "roomtone.bin"}
    args = json.loads((build / "flasher_args.json").read_text())
    require(args["flash_files"] == files and args["flash_settings"]["flash_size"] == "8MB",
            "wrong USB layout")
    for offset, limit in zip(files, (0x8000, 0x1000, 0x2000, SLOT)):
        path = build / files[offset]
        require(path.is_file() and 0 < path.stat().st_size <= limit, "missing or invalid USB resource")
    require((build / files["0xd000"]).read_bytes() == b"\xff" * 8192, "wrong initial otadata")
    tool = Path(os.environ["IDF_PATH"], "components/partition_table/gen_esp32part.py")
    table = subprocess.check_output([sys.executable, tool, build / files["0x8000"]], text=True)
    rows = [row for row in table.splitlines() if row and not row.startswith("#")]
    require(rows == ["nvs,data,nvs,0x9000,16K,", "otadata,data,ota,0xd000,8K,",
                     "phy_init,data,phy,0xf000,4K,", "ota_0,app,ota_0,0x10000,4032K,",
                     "ota_1,app,ota_1,0x400000,4032K,"], "wrong partition table")
    return dict(variant="standalone", purpose="offline build only; USB requires separate authorization; OTA disabled without signing trust", usb=files,
                minimum=size, available=SLOT, margin=SLOT-size, rollback=True)


def describe(board, commit):
    name, entry, _ = BOARDS[board]
    firmware = Path(board, "firmware")
    build = firmware / "build"
    project = json.loads((build / "project_description.json").read_text())
    config = json.loads((build / "config/sdkconfig.json").read_text())
    defaults = [firmware / "sdkconfig.defaults"]
    target = board.removesuffix(INTEGRATED)
    integrated = target != board
    hardware = target.removesuffix("_launcher")
    if hardware == "cardputer_adv":
        defaults.append(firmware / "board/cardputer_adv/sdkconfig.defaults")
        require(config["ESP_CONSOLE_NONE"], "ADV console enabled")
    if target != LAUNCHER:
        defaults.append(firmware / "standalone.defaults")
    if integrated:
        defaults.append(firmware / "station.defaults")
        require(not config.get("ESP_WIFI_NVS_ENABLED") and
                not config.get("ESP_PHY_CALIBRATION_AND_DATA_STORAGE"), "station NVS enabled")
    require(project["config_defaults"].split(";") == [str(p.resolve()) for p in defaults],
            "wrong defaults")
    require(project["target"] == config["IDF_TARGET"] == "esp32s3" and
            project["git_revision"] == "v5.4.3" and project["app_bin"] == "roomtone.bin" and
            project["project_version"] == version(board, commit), "wrong project")
    require(not config.get("SPIRAM") and "CONFIG_SPIRAM=y" not in
            (firmware / "sdkconfig").read_text().splitlines(), "PSRAM enabled")
    link = (build / "roomtone.map").read_text()
    linked = bool(re.search(r"^ +0x[0-9a-f]+ +roomtone_launcher_finish$", link, re.M))
    require(linked == (target == LAUNCHER), "wrong Launcher exit linkage")
    disassembly = subprocess.check_output(["xtensa-esp32s3-elf-objdump", "-d",
                                           "--disassemble=app_main", build / "roomtone.elf"], text=True)
    require("<app_main>:" in disassembly, "missing app_main")
    called = re.search(r"\b(?:call\d+|j)\s+[0-9a-f]+ <roomtone_start_integrated>", disassembly)
    require(bool(called) == integrated, "wrong scheduler call from app_main")
    for symbol in ("roomtone_diagnostics", "roomtone_screen", "roomtone_summary"):
        linked = bool(re.search(rf"^ +0x[0-9a-f]+ +{symbol}$", link, re.M))
        require(linked == (hardware == "cardputer_adv"), f"wrong diagnostic entry: {symbol}")
    for symbol in ("roomtone_update", "roomtone_first_boot", "roomtone_release_audio"):
        linked = bool(re.search(rf"^ +0x[0-9a-f]+ +{symbol}$", link, re.M))
        require(linked == (target != LAUNCHER), f"wrong update entry: {symbol}")
    if target == LAUNCHER:
        require(not re.search(r"^ +0x[0-9a-f]+ +(esp_ota_(begin|write|end|set_boot_partition|mark_app_valid_cancel_rollback)|roomtone_update)$", link, re.M),
                "Launcher must not self-update")
    for symbol in (entry, "roomtone_web", "httpd_ssl_start", "roomtone_audio", "roomtone_protect", "roomtone_process",
                   "i2s_channel_read", "i2s_channel_write", "i2c_master_transmit_receive"):
        require(re.search(rf"^ +0x[0-9a-f]+ +{symbol}$", link, re.M), f"missing {symbol}")
    for other, (_, excluded, _) in BOARDS.items():
        if excluded != entry:
            require(excluded not in link, f"unexpected {excluded}")
    image = build / "roomtone.bin"
    compiler = subprocess.check_output([project["c_compiler"], "--version"], text=True).splitlines()[0]
    return dict(board=board, commit=commit, file=name, size=image.stat().st_size,
                compiler=compiler, idf=project["git_revision"],
                target=config["IDF_TARGET"], psram=False, console_none=config["ESP_CONSOLE_NONE"],
                defaults=[str(p.relative_to(firmware)) for p in defaults],
                hardware=hardware, integrated=integrated, flash=8 * 1024 * 1024,
                layout=layout(target, build, config),
                memory=memory(hardware, firmware, config, link, integrated))


def check_image(board, commit, name):
    image = Path("dist", name)
    info = subprocess.check_output(["esptool.py", "--chip", "esp32s3", "image_info",
                                    "--version", "2", image], text=True).replace("\0", "")
    for field in ("Chip ID: 9 (ESP32-S3)", "Project name: roomtone", "ESP-IDF: v5.4.3",
                  "App version: " + version(board, commit)):
        require(field in info.splitlines(), f"image mismatch: {field}")
    return match(r"^Validation hash: ([0-9a-f]{64}) \(valid\)$", info)


def verify(commit):
    dist = Path("dist")
    require({p.name for p in dist.iterdir()} == {"manifest.json", *[v[0] for v in BOARDS.values()]},
            "wrong file list")
    manifest = json.loads((dist / "manifest.json").read_text())
    require(set(manifest) == set(BOARDS), "wrong board list")
    for board in BOARDS:
        record = describe(board, commit)
        record["image_digest"] = check_image(board, commit, record["file"])
        require(record == manifest[board], f"{board}: wrong metadata")
        # A previous build can carry the same version and size but a different
        # build timestamp. Bind the image to the exact output beside this map.
        require((dist / record["file"]).read_bytes() ==
                Path(board, "firmware/build/roomtone.bin").read_bytes(), "wrong build output")
        print(json.dumps(record, sort_keys=True), flush=True)
        require(record["memory"]["remaining"] >= MIN_FREE, f"{board}: internal RAM budget exceeded")


def build(commit, archive):
    dist = Path("dist")
    dist.mkdir()
    manifest = {}
    with tarfile.open(archive) as source:
        require(source.pax_headers["comment"] == commit, "wrong source commit")
        for board in BOARDS:
            name = BOARDS[board][0]
            Path(board).mkdir()
            source.extractall(board, filter="data")
            configure(commit, board)
            (dist / name).write_bytes(Path(board, "firmware/build/roomtone.bin").read_bytes())
            manifest[board] = describe(board, commit)
            manifest[board]["image_digest"] = check_image(board, commit, name)
    (dist / "manifest.json").write_text(json.dumps(manifest, indent=2))


if __name__ == "__main__":
    commit, *args = sys.argv[1:]
    require(re.fullmatch("[0-9a-f]{40}", commit), "expected full commit")
    if args:
        build(commit, *args)
    verify(commit)
