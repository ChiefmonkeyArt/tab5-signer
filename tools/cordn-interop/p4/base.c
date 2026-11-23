#include <stdlib.h>
static unsigned char buf[4096];
int main(void){ buf[0]=rand(); return malloc(buf[0])!=0; }
