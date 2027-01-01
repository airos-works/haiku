// Exercise the SCSI bounce buffer on a virtual ATAPI drive requiring
// word alignment. Watch "listarea 1" for "DMA buffer", "DMA buffer S/G
// table" and "S/G to original data" during each pause. The areas should
// disappear after 10-15 seconds of inactivity, then be created again.

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <Drivers.h>
#include <device/scsi.h>


int
main(int argc, char** argv)
{
	if (argc != 2) {
		fprintf(stderr, "Usage: %s /dev/disk/atapi/1/master/raw\n", argv[0]);
		return 1;
	}

	int fd = open(argv[1], O_RDONLY);
	if (fd < 0) {
		perror(argv[1]);
		return 1;
	}

	// An odd transfer size forces buffering on a word-aligned bus.
	unsigned char previous[36];
	for (int i = 0; i < 2; i++) {
		unsigned char data[sizeof(previous) + 1] = {};
		raw_device_command command = {};
		command.command[0] = 0x12; // INQUIRY
		command.command[4] = sizeof(previous);
		command.command_length = 6;
		command.flags = B_RAW_DEVICE_DATA_IN | B_RAW_DEVICE_REPORT_RESIDUAL;
		command.data = data;
		command.data_length = sizeof(data);
		command.timeout = 5000000;
		if (ioctl(fd, B_RAW_DEVICE_COMMAND, &command, sizeof(command)) < 0) {
			perror("INQUIRY");
			return 1;
		}
		if ((command.cam_status & 0x3f) != 1 || command.scsi_status != 0
			|| command.data_length != sizeof(previous)) {
			fprintf(stderr, "INQUIRY failed (CAM %#x, SCSI %#x)\n",
				command.cam_status, command.scsi_status);
			return 1;
		}
		printf("INQUIRY %d: %.8s %.16s\n", i + 1, data + 8, data + 16);
		fflush(stdout);
		if (i == 0) {
			memcpy(previous, data, sizeof(previous));
			sleep(17);
		} else if (memcmp(previous, data, sizeof(previous)) != 0) {
			fprintf(stderr, "INQUIRY result changed after idle period\n");
			return 1;
		}
	}

	close(fd);
	return 0;
}
