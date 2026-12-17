#include "client.h"
#include "unity.h"

#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

void setUp(void) {}
void tearDown(void) {}

static void test_rejects_unresolvable_service(void) {
    TEST_ASSERT_EQUAL_INT(-1, client_run("127.0.0.1", "not-a-port", 0));
}

static void test_reports_connection_refusal(void) {
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    TEST_ASSERT_TRUE(listener >= 0);
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof(address);
    TEST_ASSERT_EQUAL_INT(0, bind(listener, (struct sockaddr *)&address, sizeof(address)));
    TEST_ASSERT_EQUAL_INT(0, getsockname(listener, (struct sockaddr *)&address, &length));
    char port[16];
    snprintf(port, sizeof(port), "%u", (unsigned)ntohs(address.sin_port));
    close(listener);
    TEST_ASSERT_EQUAL_INT(-1, client_run("127.0.0.1", port, 0));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_rejects_unresolvable_service);
    RUN_TEST(test_reports_connection_refusal);
    return UNITY_END();
}
