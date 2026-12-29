#include <string.h>

#include "deviceconf.h"

int
main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "-p"))
		return deviceconf_show("netconf", "net.pcc", NULL);
	return deviceconf_main(argc, argv, "netconf", "hw.netpci", "[-l | -p]",
	    "No PCI network controllers found.\n");
}
