#include "cdi/common.hpp"
#include <unistd.h>

bool CDiDisc::open(const std::string &path)
{
	if (path.empty())
		return false;

	if (access(path.c_str(), F_OK) == 0)
	{
		FILE *file = fopen(path.c_str(), "r");
		if (file != NULL)
		{
			// seek to 00'02'16 LBA, address of title
			fseek(file, 0x9340, SEEK_SET);
			for (int i = 0; i < 32; i++) {
				char c = fgetc(file);
				if (c)
					Label += c;
				else
					break;
			}

			if (Label.empty())
				Label += "undefined";
			printf("[CDI] Inserted disc: %s\n", Label.c_str());

			fstr = path;
			fclose(file);
			return true;
		}

		printf("[CDI] Failed to open disc file %s\n", path.c_str());
	}
	else
	{
		printf("[CDI] Disc file not found at %s\n", path.c_str());
	}
	return false;
}

void CDiDisc::eject()
{
	if (!fstr.empty())
	{
		close_file();
		fstr.clear();
		Label.clear();
		printf("[CDI] Ejected disc\n");
	}
}