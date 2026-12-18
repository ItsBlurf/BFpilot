#include "../WfmEngine.h"
#include <stdio.h>

// CLI harness for exercising registered handlers, not just stream mocks.
int main(int argc, char **argv)
{
  if (argc < 3 || argc > 5) return 2;
  WfmEngineCallbacks limits = {};
  if (argc == 5)
  {
    if (argv[4][0] < '1' || argv[4][0] > '8' || argv[4][1]) return 2;
    limits.decodeThreads = argv[4][0] - '0';
  }
  char message[1024] = {};
  const int result = WfmEngineExtract(argv[1], argv[2],
      argc >= 4 ? argv[3] : "", false, argc == 5 ? &limits : NULL, message, sizeof(message));
  printf("engine result=%d message=%s\n", result, message);
  return result;
}
