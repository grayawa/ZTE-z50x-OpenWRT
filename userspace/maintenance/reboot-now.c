// SPDX-License-Identifier: MIT
#include <sys/reboot.h>
#include <unistd.h>

int main(void)
{
	sync();
	return reboot(RB_AUTOBOOT) ? 1 : 0;
}
