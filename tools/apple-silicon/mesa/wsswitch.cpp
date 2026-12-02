// wsswitch <n>: make workspace n (0-based) the current one; prints the old one
#include <InterfaceDefs.h>
#include <Application.h>
#include <stdio.h>
#include <stdlib.h>
int main(int argc, char** argv)
{
	BApplication app("application/x-vnd.airos-lab-wsswitch");
	int32 old = current_workspace();
	if (argc > 1)
		activate_workspace(atoi(argv[1]));
	printf("%d -> %d of %d\n", (int)old, (int)current_workspace(), (int)count_workspaces());
	return 0;
}
