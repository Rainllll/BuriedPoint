#include "buried.h"

#include <stddef.h>
#include <stdio.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%d: %s\n", __LINE__, #expr); return 1; \
} } while (0)

_Static_assert(offsetof(BuriedConfig, upload_batch_size) == 7 * sizeof(char*), "BuriedConfig ABI");

int main(int argc, char **argv) {
    CHECK(argc == 2);
    CHECK(Buried_Create(NULL) == NULL);
    CHECK(Buried_Create("") == NULL);
    Buried_Destroy(NULL);
    Buried *sdk = Buried_Create(argv[1]);
    CHECK(sdk != NULL);
    CHECK(Buried_Report(sdk, "event", "{}", 1) == 2);
    CHECK(Buried_Start(sdk, NULL) == 1);

    BuriedConfig cfg = {0};
    cfg.host = "127.0.0.1";
    cfg.port = "1";
    cfg.topic = "events";
    cfg.custom_data = "{";
    CHECK(Buried_Start(sdk, &cfg) == 1);
    cfg.custom_data = NULL;
    CHECK(Buried_Start(sdk, &cfg) == 0);
    CHECK(Buried_Start(sdk, &cfg) == 2);

    uint32_t batch = 0, interval = 0;
    CHECK(Buried_GetUploadConfig(sdk, &batch, &interval) == 0);
    CHECK(batch == 10 && interval == 5000);
    CHECK(Buried_SetUploadConfig(sdk, 5, 60000) == 0);
    CHECK(Buried_SetUploadConfig(sdk, 7, 99) == 2);
    CHECK(Buried_GetUploadConfig(sdk, &batch, &interval) == 0);
    CHECK(batch == 5 && interval == 60000);
    CHECK(Buried_GetUploadConfig(sdk, NULL, NULL) == 0);
    CHECK(Buried_Report(sdk, NULL, "data", 2) == 1);
    CHECK(Buried_Report(sdk, "title", NULL, 1) == 1);
    CHECK(Buried_Report(sdk, "\xff", "{}", 1) == 1);
    CHECK(Buried_Report(sdk, "rust-event", "{}", 9) == 0);
    CHECK(Buried_Flush(sdk) == 0);
    CHECK(Buried_Report(sdk, "last-event", "{}", 4) == 0);
    Buried_Destroy(sdk);
    CHECK(Buried_Report(sdk, "event", "{}", 1) == 1);
    Buried_Destroy(sdk);
    return 0;
}
