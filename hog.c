#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	volatile uint64_t *ctr;
	volatile uint64_t x = 1;
	int fd;

	if (argc < 2) {
		fprintf(stderr, "usage: %s FILE\n", argv[0]);
		return 1;
	}
	fd = open(argv[1], O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0 || ftruncate(fd, 4096) < 0)
		return 1;
	ctr = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (ctr == MAP_FAILED)
		return 1;
	for (;;) {
		for (int i = 0; i < 65536; i++)
			x = x * 6364136223846793005ULL + 1442695040888963407ULL;
		(*ctr)++;
	}
}
