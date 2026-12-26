#include <ioman.h>
#include <string.h>
#include <sysmem.h>

#include "card.h"
#include "check.h"

#define ENODEV_RESULT (-19)
#define SETTINGS "ip=192.168.1.10 mask=255.255.255.0 gw=192.168.1.1 server=10.0.0.2:62977 key=00112233445566778899aabbccddeeff"

_Alignas(4) unsigned char test_windows[3 * 256];
static const char *cards[2]; /* each card's file, NULL = no file */
static int no_device, busy_window, open_fds;

int open(const char *name, int mode)
{
    CHECK_EQ(mode, FIO_O_RDONLY);
    CHECK(strcmp(name, "mc0:" CARD_CONFIG) == 0 || strcmp(name, "mc1:" CARD_CONFIG) == 0);
    if (no_device)
        return ENODEV_RESULT;
    if (cards[name[2] - '0'] == NULL)
        return -4;
    open_fds++;
    return 3 + name[2] - '0';
}

int close(int fd)
{
    CHECK(fd == 3 || fd == 4);
    open_fds--;
    return 0;
}

int read(int fd, void *ptr, size_t size)
{
    size_t n = strlen(cards[fd - 3]);
    if (n > size)
        n = size;
    memcpy(ptr, cards[fd - 3], n);
    return (int)n;
}

void *AllocSysMemory(int mode, int size, void *ptr)
{
    CHECK_EQ(mode, ALLOC_ADDRESS);
    CHECK_EQ(size, 256);
    return ptr == test_windows + busy_window * 256 ? NULL : ptr;
}

static void start(const char *card0, const char *card1)
{
    memset(test_windows, 0xA5, sizeof(test_windows));
    cards[0] = card0;
    cards[1] = card1;
    no_device = 0;
    busy_window = -1;
}

static int holds_key(void)
{
    unsigned int i;
    for (i = 0; i + 8 <= sizeof(test_windows); i++)
        if (memcmp(test_windows + i, "00112233", 8) == 0)
            return 1;
    return 0;
}

static void expect_config(const char *want)
{
    char text[CARD_CONFIG_SIZE];

    memset(text, 'x', sizeof(text));
    CHECK_EQ(card_read_config(text), strlen(want));
    CHECK(strcmp(text, want) == 0);
    CHECK_EQ(open_fds, 0);
}

/* POPStarter loads the driver before and after an IOP reset. Only the first
 * one can read the cards */
static void test_both_loads(void)
{
    start(SETTINGS "\n", "ip=1.2.3.4");
    expect_config(SETTINGS "\n");
    no_device = 1;
    expect_config(SETTINGS "\n");
    CHECK(!holds_key());
    expect_config(""); /* used once */
}

static void test_second_card(void)
{
    start(NULL, SETTINGS);
    expect_config(SETTINGS);
    no_device = 1;
    expect_config(SETTINGS);
}

/* A card without settings must not bring back an earlier game's */
static void test_no_settings(void)
{
    start(SETTINGS, NULL);
    expect_config(SETTINGS);
    cards[0] = NULL;
    expect_config("");
    CHECK(!holds_key());
    no_device = 1;
    expect_config("");
}

static void test_nothing_kept(void)
{
    start(NULL, NULL);
    no_device = 1;
    expect_config("");
    CHECK_EQ(test_windows[0], 0xA5); /* another module's memory */
}

/* The reset can overwrite a copy, and what is there then isn't ours */
static void test_damaged_copy(void)
{
    start(SETTINGS, NULL);
    expect_config(SETTINGS);
    test_windows[100] ^= 1;
    no_device = 1;
    expect_config(SETTINGS);
    CHECK_EQ(memcmp(test_windows + 12, "ip=", 3), 0); /* left alone */
}

static void test_window_in_use(void)
{
    start(SETTINGS, NULL);
    busy_window = 0;
    expect_config(SETTINGS);
    CHECK_EQ(test_windows[0], 0xA5);
    CHECK_EQ(test_windows[255], 0xA5);
    no_device = 1;
    expect_config(SETTINGS);
}

static void test_too_long(void)
{
    char text[CARD_CONFIG_SIZE + 1];

    memset(text, 'a', sizeof(text));
    text[CARD_CONFIG_SIZE] = 0;
    start(text, NULL);
    expect_config("");
    text[CARD_CONFIG_SIZE - 1] = 0;
    expect_config(text);
}

static void test_split(void)
{
    char text[] = "  ip=1.2.3.4\tserver=5.6.7.8\r\nkey=ab \n", blank[] = " \r\n", many[] = "a b c d e f g h i j";
    char *argv[CARD_MAX_ARGS];

    CHECK_EQ(card_split_args(text, argv), 4);
    CHECK(strcmp(argv[1], "ip=1.2.3.4") == 0);
    CHECK(strcmp(argv[2], "server=5.6.7.8") == 0);
    CHECK(strcmp(argv[3], "key=ab") == 0);
    CHECK_EQ(card_split_args(blank, argv), 1);
    CHECK_EQ(card_split_args(many, argv), CARD_MAX_ARGS);
    CHECK(strcmp(argv[CARD_MAX_ARGS - 1], "g") == 0);
}

int main(void)
{
    RUN(test_both_loads);
    RUN(test_second_card);
    RUN(test_no_settings);
    RUN(test_nothing_kept);
    RUN(test_damaged_copy);
    RUN(test_window_in_use);
    RUN(test_too_long);
    RUN(test_split);
    return DONE("card");
}
