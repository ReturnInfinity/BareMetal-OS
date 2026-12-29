#!/usr/bin/env bash

set +e
export EXEC_DIR="$PWD"
export OUTPUT_DIR="$EXEC_DIR/sys"

cmd=( qemu-system-x86_64
	-machine q35 #,hpet=off

# CPU (only 1 cpu type should be uncommented)
	-smp sockets=1,cpus=4
	-cpu Westmere
#	-cpu Westmere,x2apic,pdpe1gb
#	-cpu host -enable-kvm

# RAM
	-m 256 # Value is in Megabytes

# Video
	-device VGA,edid=on,xres=1024,yres=768

# Network configuration. Use one controller on testnet1 and, optionally, one on testnet2
	-netdev socket,id=testnet1,listen=:1234
#	-netdev socket,id=testnet2,listen=:1235
# Intel 82540EM
#	-device e1000,netdev=testnet1,mac=10:11:12:08:25:40
#	-device e1000,netdev=testnet2,mac=11:12:13:08:25:40
# Intel 82574L
#	-device e1000e,netdev=testnet1,mac=10:11:12:08:25:74
#	-device e1000e,netdev=testnet2,mac=11:12:13:08:25:74
# VIRTIO
	-device virtio-net-pci,netdev=testnet1,mac=10:11:12:00:1A:F4 #,disable-legacy=on,disable-modern=false
#	-device virtio-net-pci,netdev=testnet2,mac=11:12:13:00:1A:F4 #,disable-legacy=on,disable-modern=false

# Disk configuration. Use one controller.
	-drive id=disk0,file="sys/baremetal_os.img",if=none,format=raw
# NVMe
#	-device nvme,serial=12345678,drive=disk0
# AHCI
#	-device ide-hd,drive=disk0
# VIRTIO-Block
	-device virtio-blk,drive=disk0 #,disable-legacy=on,disable-modern=false
# VIRTIO-SCSI
#	-device virtio-scsi-pci #,disable-legacy=on,disable-modern=false
#	-device scsi-hd,drive=disk0
# Floppy
#	-drive format=raw,file="sys/floppy.img",index=0,if=floppy

# USB
#	-device qemu-xhci # Supports MSI-X
#	-device nec-usb-xhci # Supports MSI-X and MSI

# HID
#	-device usb-mouse
#	-device usb-kbd
#	-device virtio-keyboard

# Serial configuration
# Expose serial port to telnet
#	-serial telnet:localhost:8023,server,nowait,logfile="sys/serial.log"
# Output serial to file
	-serial file:"sys/serial.log"
# Output serial to console
#	-chardev stdio,id=char0,logfile="sys/serial.log",signal=off
#	-serial chardev:char0

# Debugging
# Enable monitor mode
	-monitor telnet:localhost:8086,server,nowait
# Enable GDB debugging
#	-s
# Wait for GDB before starting execution
#	-S
# Output network traffic to file
#	-object filter-dump,id=testnet,netdev=testnet,file=net.pcap
# Trace options
#	-trace "e1000e_core*"
#	-trace "virt*"
#	-trace "apic*"
#	-trace "msi*"
#	-trace "usb*"
#	-d trace:memory_region_ops_* # Or read/write
#	-d int # Display interrupts
# Prevent QEMU for resetting (triple fault)
#	-no-shutdown -no-reboot
)

# see if APPS was defined
# eg APPS="hello.app systest.app" ./baremetal.sh setup
# if APPS is empty then supply the default apps
# this allows the user to build their own apps and have
# them installed in the BMFS
if [ "x$APPS" = x ]; then
	APPS="hello.app sysinfo.app systest.app"
	if [ "$(uname)" != "Darwin" ]; then
		APPS="$APPS helloc.app raytrace.app cube3d.app edit.app cc.app hello.c tour.c"
	fi
fi
# see if BMFS_SIZE was defined for custom disk sizes
if [ "x$BMFS_SIZE" = x ]; then
	BMFS_SIZE=128
fi

function baremetal_clean {
	rm -rf src
	rm -rf sys
}

function baremetal_setup {
	echo -e "BareMetal OS Setup\n==================="
	baremetal_clean

	mkdir src
	mkdir sys

	echo -n "Pulling code from GitHub"

	if [ "$1" = "dev" ]; then
		echo -n " (Dev Env)... "
		setup_args=" -q"
	else
		echo -n "... "
		setup_args=" -q --depth 1"
	fi

	cd src
	git clone https://github.com/ReturnInfinity/Pure64.git $setup_args
	git clone https://github.com/ReturnInfinity/BareMetal.git $setup_args
	git clone https://github.com/ReturnInfinity/BareMetal-Monitor.git $setup_args
	git clone https://github.com/ReturnInfinity/BMFS.git $setup_args
	git clone https://github.com/ReturnInfinity/BareMetal-Demo.git $setup_args
	cd ..
	echo "OK"

	if [ -x "$(command -v mformat)" ]; then
		echo -n "Downloading UEFI firmware... "
		cd sys
		if [ -x "$(command -v curl)" ]; then
			curl -s -O https://cdn.download.clearlinux.org/image/OVMF.fd
		else
			wget -q https://cdn.download.clearlinux.org/image/OVMF.fd
		fi
		cd ..
		echo "OK"
	else
		echo "Skipping UEFI firmware download due to missing mtools..."
	fi

	echo -n "Preparing dependancies... "
	cd src/BareMetal-Monitor
	./setup.sh
	cd ../..
	cd src/BareMetal-Demo
	./setup.sh
	cd ../..
	echo "OK"

	baremetal_build

	echo -n "Copying software to disk image... "
	baremetal_install
	baremetal_install_demos
	echo "OK"

	echo -e "\nSetup Complete. Use './baremetal.sh run' to start."
}

# Initialize disk images
function init_imgs { # arg 1 is BMFS size in MiB
	echo -n "Creating disk image files... "
	cd sys
	dd if=/dev/zero of=bmfs.img count=$1 bs=1048576 > /dev/null 2>&1
	dd if=/dev/zero of=bmfs-lite.img count=1 bs=1048576 > /dev/null 2>&1
	if [ -x "$(command -v mformat)" ]; then
		mformat -t 128 -h 2 -s 1024 -C -F -i fat32.img
		mmd -i fat32.img ::/EFI > /dev/null 2>&1
		mmd -i fat32.img ::/EFI/BOOT > /dev/null 2>&1
		retVal=$?
		if [ $retVal -ne 0 ]; then
			echo -n "no UEFI support (due to bad mtools), "
		fi
		echo "\EFI\BOOT\BOOTX64.EFI" > startup.nsh
		mcopy -i fat32.img startup.nsh ::/
		rm startup.nsh
	else
		dd if=/dev/zero of=fat32.img count=128 bs=1048576 > /dev/null 2>&1
	fi
	echo "OK"

	cd ..
}

function update_dir {
	echo "Updating $1..."
	cd "$1"
	git pull -q
	cd "$EXEC_DIR"
}

function baremetal_update {
	git pull -q
	baremetal_src_check
	update_dir "src/Pure64"
	update_dir "src/BareMetal"
	update_dir "src/BareMetal-Monitor"
	update_dir "src/BMFS"
	update_dir "src/BareMetal-Demo"
}

function build_dir {
	cd "$1"
	if [ -e "build.sh" ]; then
		./build.sh
	fi
	if [ -e "install.sh" ]; then
		./install.sh
	fi
	if [ -e "Makefile" ]; then
		make --quiet
	fi
	mv bin/* "${OUTPUT_DIR}"
	cd "$EXEC_DIR"
}

# Build the BareMetal kernel from a temporary copy with required fixes applied.
# The upstream clone in src/BareMetal is left untouched.
function build_baremetal_kernel {
	local patch_file="$EXEC_DIR/tools/patches/virtio-blk-write.patch"
	local source_dir="$EXEC_DIR/src/BareMetal"
	if [ -f "$patch_file" ] && grep -q 'btc bx, 1' "$source_dir/src/drivers/nvs/virtio-blk.asm" 2>/dev/null; then
		local temp_dir
		temp_dir="$(mktemp -d "${TMPDIR:-/tmp}/baremetal-kernel.XXXXXX")"
		cp -a "$source_dir" "$temp_dir/BareMetal"
		if patch -s -p1 -d "$temp_dir/BareMetal" < "$patch_file"; then
			build_dir "$temp_dir/BareMetal"
		else
			echo "Warning - failed to patch virtio-blk writes; building unpatched kernel"
			build_dir "$source_dir"
		fi
		rm -rf "$temp_dir"
	else
		build_dir "$source_dir"
	fi
}

function build_tools {
	if [ "$(uname)" = "Darwin" ]; then
		return
	fi
	if [ ! -x "$EXEC_DIR/tools/build.sh" ]; then
		echo "tools/build.sh is missing or not executable" >&2
		exit 1
	fi
	if ! BMFS_SIZE="$BMFS_SIZE" "$EXEC_DIR/tools/build.sh" "$OUTPUT_DIR"; then
		echo "FAILED" >&2
		exit 1
	fi
}

# Build the source code and create the software files
function baremetal_build {
	baremetal_src_check
	echo -n "Assembling source code... "
	build_dir "src/Pure64"
	build_baremetal_kernel
	build_dir "src/BareMetal-Monitor"
	build_dir "src/BMFS"
	build_dir "src/BareMetal-Demo"
	echo "OK"

	init_imgs $BMFS_SIZE

	# Build on-device development tools
	if [ "$(uname)" != "Darwin" ]; then
		echo -n "Building on-device tools... "
		build_tools
		echo "OK"
	fi

	cd "$OUTPUT_DIR"

	# Inject a program binary into to the kernel (ORG 0x001E0000)
	if [ "$#" -ne 1 ]; then
		cat pure64-bios.sys kernel.sys monitor.bin > software-bios.sys
		cat pure64-uefi.sys kernel.sys monitor.bin > software-uefi.sys
	else
		if [ -f $1 ]; then
			cat pure64-bios.sys kernel.sys $1 > software-bios.sys
			cat pure64-uefi.sys kernel.sys $1 > software-uefi.sys
		else
			echo "$1 does not exist. Skipping binary injection"
		fi
	fi
	softwaresize=$(wc -c <software-bios.sys)
	if [ $softwaresize -gt 32768 ]; then
		echo "Warning - BIOS binary is larger than 32768 bytes!"
	fi
	softwaresize=$(wc -c <software-uefi.sys)
	if [ $softwaresize -gt 32768 ]; then
		echo "Warning - UEFI binary is larger than 32768 bytes!"
	fi

	# Copy software to BMFS for BIOS loading
	dd if=software-bios.sys of=bmfs.img bs=4096 seek=2 conv=notrunc > /dev/null 2>&1

	# Prep UEFI loader
	cp uefi.sys BOOTX64.EFI
	dd if=software-uefi.sys of=BOOTX64.EFI bs=4096 seek=1 conv=notrunc > /dev/null 2>&1
	dd if=bmfs-lite.img of=BOOTX64.EFI bs=1024 seek=64 conv=notrunc > /dev/null 2>&1

	dd if=/dev/zero of=floppy.img count=2880 bs=512 > /dev/null 2>&1

	echo -n "Formatting BMFS disk... "
	./bmfs bmfs.img format
	echo "OK"

	cd ..
}

# Install system software (boot sector, Pure64, kernel) to various storage images
function baremetal_install {
	baremetal_sys_check
	cd "$OUTPUT_DIR"

	# Copy UEFI boot to disk image
	if [ -x "$(command -v mcopy)" ]; then
		mcopy -oi fat32.img BOOTX64.EFI ::/EFI/BOOT/BOOTX64.EFI > /dev/null 2>&1
		retVal=$?
		if [ $retVal -ne 0 ]; then
			echo -n "no UEFI support (due to bad mtools), "
		fi
	fi

	# Copy first 3 bytes of MBR (jmp and nop)
	dd if=bios.sys of=fat32.img bs=1 count=3 conv=notrunc > /dev/null 2>&1
	# Copy MBR code starting at offset 90
	dd if=bios.sys of=fat32.img bs=1 skip=90 seek=90 count=356 conv=notrunc > /dev/null 2>&1
	# Copy Bootable flag (in case of no mtools)
	dd if=bios.sys of=fat32.img bs=1 skip=510 seek=510 count=2 conv=notrunc > /dev/null 2>&1

	# Create FAT32/BMFS hybrid disk
	cat fat32.img bmfs.img > baremetal_os.img

	# Create Floppy bootable system disk
	cat bios-floppy.sys software-bios.sys > floppy.sys
	dd if=floppy.sys of=floppy.img conv=notrunc > /dev/null 2>&1

	# Create BMFS BIOS disk for hypervisors
	cp bmfs.img baremetal_os_bios.img
	# Copy first 3 bytes of MBR (jmp and nop)
	dd if=bios-novideo.sys of=baremetal_os_bios.img bs=1 count=3 conv=notrunc > /dev/null 2>&1
	# Copy MBR code starting at offset 90
	dd if=bios-novideo.sys of=baremetal_os_bios.img bs=1 skip=90 seek=90 count=356 conv=notrunc > /dev/null 2>&1
	# Copy Bootable flag (in case of no mtools)
	dd if=bios-novideo.sys of=baremetal_os_bios.img bs=1 skip=510 seek=510 count=2 conv=notrunc > /dev/null 2>&1
	# Copy software (Pure64, kernel, etc) to disk
	dd if=software-bios.sys of=baremetal_os_bios.img bs=4096 seek=2 conv=notrunc > /dev/null 2>&1

	cd ..
}

# Copy demos to disk and RAM drive images, update file disk images
function baremetal_install_demos {
	baremetal_sys_check
	cd "$OUTPUT_DIR"

	# Build disk image
	for app in $APPS; do
		./bmfs bmfs.img write $app
	done

	# Build RAM drive image
	./bmfslite bmfs-lite.img initialize
	for app in $APPS; do
		./bmfslite bmfs-lite.img write $app
	done

	# Create FAT32/BMFS hybrid disk
	cat fat32.img bmfs.img > baremetal_os.img

	# Copy RAM drive image
	dd if=bmfs-lite.img of=BOOTX64.EFI bs=1024 seek=64 conv=notrunc > /dev/null 2>&1
	dd if=bmfs-lite.img of=floppy.img bs=1024 seek=64 conv=notrunc > /dev/null 2>&1

	# Copy UEFI boot + RAM Drive to disk image
	if [ -x "$(command -v mcopy)" ]; then
		mcopy -oi fat32.img BOOTX64.EFI ::/EFI/BOOT/BOOTX64.EFI > /dev/null 2>&1
		retVal=$?
		if [ $retVal -ne 0 ]; then
			echo -n "no UEFI support (due to bad mtools), "
		fi
	fi

	# Create FAT32/BMFS hybrid disk
	cat fat32.img bmfs.img > baremetal_os.img

	cd ..
}

function baremetal_run {
	baremetal_sys_check
	echo "Starting QEMU..."

	cmd+=( -name "BareMetal OS" )

	"${cmd[@]}" #execute the cmd string
}

function baremetal_run-uefi {
	baremetal_sys_check
	echo "Starting QEMU (UEFI)..."

	cmd+=( -bios sys/OVMF.fd )
	cmd+=( -name "BareMetal OS UEFI" )

	#execute the cmd string
	if [ -x "$(command -v mformat)" ]; then
		"${cmd[@]}"
	else
		echo -n "Unable to run UEFI image due to missing mtools"
	fi
}

function baremetal_run_netclient {
	baremetal_sys_check
	# Make a copy of the latest disk image
	cp sys/baremetal_os.img sys/baremetal_os2.img
	# Start up a VM and connect to the first instance
	echo "Starting QEMU..."
	cmd=( qemu-system-x86_64
		-machine q35
		-name "BareMetal OS (Second Instance)"
		-m 256
		-smp sockets=1,cpus=4
		-netdev socket,id=testnet1,connect=127.0.0.1:1234
		-device e1000,netdev=testnet1,mac=10:11:12:13:CA:FE
#		-netdev socket,id=testnet2,connect=127.0.0.1:1235
#		-device e1000,netdev=testnet2,mac=10:11:12:13:CA:FF
		-drive id=disk0,file="sys/baremetal_os2.img",if=none,format=raw
		-device ahci,id=ahci
		-device ide-hd,drive=disk0,bus=ahci.0
	)
	"${cmd[@]}"
}

function baremetal_vdi {
	baremetal_sys_check
	echo "Creating VDI image..."
	VDI="3C3C3C2051454D5520564D205669727475616C204469736B20496D616765203E3E3E0A00000000000000000000000000000000000000000000000000000000007F10DABE010001008001000001000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000020000000600000000000000000000000000000002000000000000000000100000000000001000000000000001000004000000AE8AA5DE02E79043BE0B20DA0E2863EC00D36EACC7B88D4AA988CF098BC1C90200000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"

	qemu-img convert -O vdi "$OUTPUT_DIR/baremetal_os.img" "$OUTPUT_DIR/BareMetal_OS.vdi"

	echo $VDI > "$OUTPUT_DIR/VDI_UUID.hex"
	xxd -r -p "$OUTPUT_DIR/VDI_UUID.hex" "$OUTPUT_DIR/VDI_UUID.bin"

	dd if="$OUTPUT_DIR/VDI_UUID.bin" of="$OUTPUT_DIR/BareMetal_OS.vdi" count=1 bs=512 conv=notrunc > /dev/null 2>&1

	rm "$OUTPUT_DIR/VDI_UUID.hex"
	rm "$OUTPUT_DIR/VDI_UUID.bin"
}

function baremetal_vmdk {
	baremetal_sys_check
	echo "Creating VMDK image..."
	qemu-img convert -O vmdk "$OUTPUT_DIR/baremetal_os.img" "$OUTPUT_DIR/BareMetal_OS.vmdk"
}

function baremetal_vpc {
	baremetal_sys_check
	echo "Creating VPC image..."
	qemu-img convert -O vpc "$OUTPUT_DIR/baremetal_os.img" "$OUTPUT_DIR/BareMetal_OS.vpc"
}

function baremetal_bnr {
	baremetal_build
	baremetal_install
	baremetal_install_demos
	baremetal_run
}

function baremetal_bnr-uefi {
	baremetal_build
	baremetal_install
	baremetal_install_demos
	baremetal_run-uefi
}

function baremetal_app {
	baremetal_sys_check
	cd sys
	if [ -f $1 ]; then
		./bmfs bmfs.img format /force
		./bmfs bmfs.img write $1
		cat fat32.img bmfs.img > baremetal_os.img
		cd ..
	else
		echo "$1 does not exist."
		cd ..
	fi
}

function baremetal_tools {
	baremetal_sys_check
	echo -n "Building on-device tools... "
	build_tools
	echo "OK"
}

function baremetal_help {
	echo "BareMetal-OS Script"
	echo "Available commands:"
	echo "clean    - Clean the src and bin folders"
	echo "setup    - Clean and setup"
	echo "update   - Pull in the latest code"
	echo "build    - Build source code"
	echo "install  - Install binary to disk image"
	echo "demos    - Install demos to disk image"
	echo "tools    - Build the on-device editor and C compiler"
	echo "run      - Run the OS via QEMU"
	echo "run-uefi - Run the OS via QEMU in UEFI mode"
	echo "run-2    - Run a second instance of BareMetal for network testing"
	echo "vdi      - Generate VDI disk image for VirtualBox"
	echo "vmdk     - Generate VMDK disk image for VMware"
	echo "vpc      - Generate VPC disk image for HyperV"
	echo "bnr      - Build 'n Run"
	echo "bnr-uefi - Build 'n Run in UEFI mode"
	echo "*.app    - Install and run an app"
}

function baremetal_src_check {
	if [ ! -d src ]; then
		echo "Files are missing. Please run './baremetal.sh setup' first."
		exit 1
	fi
}

function baremetal_sys_check {
	if [ ! -d sys ]; then
		echo "Files are missing. Please run './baremetal.sh setup' first."
		exit 1
	fi
}

if [ $# -eq 0 ]; then
	baremetal_help
elif [ $# -eq 1 ]; then
	if [ "$1" == "setup" ]; then
		baremetal_setup
	elif [ "$1" == "clean" ]; then
		baremetal_clean
	elif [ "$1" == "build" ]; then
		baremetal_build
	elif [ "$1" == "install" ]; then
		baremetal_install
	elif [ "$1" == "update" ]; then
		baremetal_update
	elif [ "$1" == "help" ]; then
		baremetal_help
	elif [ "$1" == "run" ]; then
		baremetal_run
	elif [ "$1" == "run-uefi" ]; then
		baremetal_run-uefi
	elif [ "$1" == "run-2" ]; then
		baremetal_run_netclient
	elif [ "$1" == "demos" ]; then
		baremetal_install_demos
	elif [ "$1" == "tools" ]; then
		baremetal_tools
	elif [ "$1" == "vdi" ]; then
		baremetal_vdi
	elif [ "$1" == "vmdk" ]; then
		baremetal_vmdk
	elif [ "$1" == "vpc" ]; then
		baremetal_vpc
	elif [ "$1" == "bnr" ]; then
		baremetal_bnr
	elif [ "$1" == "bnr-uefi" ]; then
		baremetal_bnr-uefi
	elif [[ "$*" == *".app"* ]]; then
		baremetal_app $1
	else
		echo "Invalid argument '$1'"
	fi
elif [ $# -eq 2 ]; then
	if [ "$1" == "build" ]; then
		baremetal_build $2
	elif [ "$1" == "install" ]; then
		baremetal_install $2
	elif [ "$1" == "setup" ]; then
		baremetal_setup $2
	fi
fi
