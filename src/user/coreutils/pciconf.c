#include <string.h>
#include "deviceconf.h"

int
main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "-g"))
		return deviceconf_show("pciconf", "hw.i915", 0);
	return deviceconf_main(argc, argv, "pciconf", "hw.pci", "[-l | -g]", 0);
}
