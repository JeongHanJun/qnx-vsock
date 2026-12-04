/* A program to push into the VM in the demo. */
#include <stdio.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>

int main(void)
{
    printf("hello from QNX: pid %d, %d CPU(s), built with qcc\n",
           getpid(), _syspage_ptr->num_cpu);
    return 0;
}
