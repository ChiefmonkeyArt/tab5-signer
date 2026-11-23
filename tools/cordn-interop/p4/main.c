#include <stddef.h>
#include <stdlib.h>
long cmls_probe(const unsigned char*, size_t, const unsigned char*, size_t, unsigned, unsigned char*, size_t);
void esp_fill_random(unsigned char *b, size_t n){ for(size_t i=0;i<n;i++) b[i]=rand(); }
static unsigned char buf[4096];
int main(void){ return (int)cmls_probe(buf, 64, buf, 100, (unsigned)rand(), buf, sizeof buf); }
