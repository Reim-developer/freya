#define _POSIX_C_SOURCE 200809L

#include "test_util.h"
#include "unity.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET TestSocket;
#define TEST_INVALID_SOCKET INVALID_SOCKET
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int TestSocket;
#define TEST_INVALID_SOCKET (-1)
#endif

#if defined(_MSC_VER)
/* mbedTLS PSA headers use a zero-sized array member, which
   MSVC reports as C4200 under /W4; the warning is in the
   third-party header, not in this file. */
#pragma warning(push)
#pragma warning(disable : 4200)
#endif
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/md.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/pk.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include <brotli/encode.h>
#if defined(_WIN32)
/* nghttp2.h uses ssize_t, which MSVC does not provide. */
#include <stddef.h>
typedef ptrdiff_t ssize_t;
#endif
#include <nghttp2/nghttp2.h>
#include <zlib.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

void setUp(void) {}
void tearDown(void) {}

/* Local HTTP/HTTPS servers on 127.0.0.1 with an ephemeral port.
   The TLS server presents a localhost certificate signed by the
   test CA below, so verification success and failure are both
   exercised without any external network. */

/* Test-only certificates: a CA and a localhost server cert
   generated for this test; the private key protects nothing. */
static const char TEST_CA_PEM[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIDETCCAfmgAwIBAgIURY5l6GW7xE8/Xn/HZB/X8J5xYAUwDQYJKoZIhvcNAQEL\n"
    "BQAwGDEWMBQGA1UEAwwNRnJleWEgVGVzdCBDQTAeFw0yNjEyMjAwNTUwMDBaFw0z\n"
    "NjEyMTcwNTUwMDBaMBgxFjAUBgNVBAMMDUZyZXlhIFRlc3QgQ0EwggEiMA0GCSqG\n"
    "SIb3DQEBAQUAA4IBDwAwggEKAoIBAQCOKdP13iIJrR/7IqKy3tGG2+srmeHKK/kY\n"
    "WMMfyl5TbBhUOEu7Y+VQ95BYbsq5EhuP/+TRdv7F+0TfsYwQt9eTsizSHsmNlfOW\n"
    "Lma51qgifSvUUPzgV6YxAK6k4JfZnsXdCZWYqCmWTKVASRygao9/2RmyOwVPDPrf\n"
    "CoAJPWPk2M2J1lOCWurNwNDbr8b8DYF/9cVpFXvKvreJAJQFfz7HNLsFr01ga20K\n"
    "NxUPN9HPtWGYT2iu/IP5pyLJ0CXj2g1TzqRBmcBH1pzVFi9ARnsCGBL7ypVo2/bH\n"
    "gsScsH+/NMl4OMUmzWfKrwThHuEk9iVXuXtb7H9nZSa3lo+soa0xAgMBAAGjUzBR\n"
    "MB0GA1UdDgQWBBSEkRlAytVbVQj//h8TjGHlz7683TAfBgNVHSMEGDAWgBSEkRlA\n"
    "ytVbVQj//h8TjGHlz7683TAPBgNVHRMBAf8EBTADAQH/MA0GCSqGSIb3DQEBCwUA\n"
    "A4IBAQB+emjrF1/w3fkOutRTvehVzLw4Sn+qq1HvKZzAvmZGTmeu6gR9oBwjjPhD\n"
    "ga0+HY4+2SxCppguuKxdGFC5Vb2EI6TTBWYJZje6/Ee/dLMYj+FpbW8cu7cWbcR1\n"
    "/lmL92clKPYiLSJpkLgUDqzkm//XlVI2BZ2KGFdVeRhp7BIBJzMo5O2A9jTDv5Sn\n"
    "LfkYB47b6H2G5iF7mUmhpEXXy+av+MGwz3QAE0fUBruFJZFAg4c9gYDzJj4/nTVl\n"
    "z9vG1bjeexYVFhCXhOUmu7t05B6zf8Rl1uy7Ru26LK88DtT9J2QvD39/bPDjVnWo\n"
    "t9MNZlikoe/8xqYPGhosjqfILFY8\n"
    "-----END CERTIFICATE-----\n";
static const char TEST_OTHER_CA_PEM[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIDBzCCAe+gAwIBAgIUQ0jC6I6L23tRqg7yA1n7oN18G+wwDQYJKoZIhvcNAQEL\n"
    "BQAwEzERMA8GA1UEAwwIT3RoZXIgQ0EwHhcNMjYxMjIwMDU1MDAxWhcNMzYxMjE3\n"
    "MDU1MDAxWjATMREwDwYDVQQDDAhPdGhlciBDQTCCASIwDQYJKoZIhvcNAQEBBQAD\n"
    "ggEPADCCAQoCggEBALmJhGurDYZI4w2aZ5oVsbprk/AshwY+yb8mgWJWo4ifUPJY\n"
    "Oq+iSA9RnME88cao4tlUvip2WgZ2QB+19YBmXQrvoFNH4RVsY15lx1fi6Xm6UChh\n"
    "d4BusNMXbBnx7tEUYRpVTjQCTGufzy9nw33b9Q1O1AdScJy80GbLilPcfxU7xhHa\n"
    "g2zqScHD8lu/oMqIpgcbTSlTF7wDkEJ7Q1roNxsWsFCoK5PVuoXUGjmIXgt7t2qT\n"
    "EgpUYUmKk2A1WAAHJlT9Gx5896bear45+NX6npb9mBwR8dLpzSkbJLDGW+haFqM1\n"
    "Kbd32mUkeBrvD19/sFbUeard9GzyIzGps93RD9kCAwEAAaNTMFEwHQYDVR0OBBYE\n"
    "FLJSzP5fH6DbN/ebtjWQVWVtJzb8MB8GA1UdIwQYMBaAFLJSzP5fH6DbN/ebtjWQ\n"
    "VWVtJzb8MA8GA1UdEwEB/wQFMAMBAf8wDQYJKoZIhvcNAQELBQADggEBAHA8majc\n"
    "4RF0jOsYAPuKtJkNWS2hMc8tdLibeI3k/8Q0MqM0BmO+Qpel0tvSqWiMAnhsVMHH\n"
    "hQM8yXe6r8n2Sf4Eue3M6i381IUCaFZ7s66j8jmdSsceUbL+9XV4exTKTuZgfZa5\n"
    "WeuUsHDWXYx3W1xf0nne6kVmRCBuqmAjAbhjGl2huZzgmkBBdKVHvzIRfIpSol39\n"
    "DEygrmyhQ92Dm5a2ejaMmzTrP+5HKnTb2GWMAcvrah6uj90mpN4o2sus3xbCsYcL\n"
    "DGG5b/OOjBsKZBVTtGoUgLk3i8kivltp3E0cwZsiP5+T8DRsR8ZmnqDk9+Jht8mP\n"
    "2GQU80nG1GeTdI0=\n"
    "-----END CERTIFICATE-----\n";
static const char TEST_SERVER_PEM[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIDLTCCAhWgAwIBAgIUH7ZUG9rfvCbUcM+oZh4vtdBe8nswDQYJKoZIhvcNAQEL\n"
    "BQAwGDEWMBQGA1UEAwwNRnJleWEgVGVzdCBDQTAeFw0yNjEyMjAwNTUwMDFaFw0z\n"
    "NjEyMTcwNTUwMDFaMBQxEjAQBgNVBAMMCWxvY2FsaG9zdDCCASIwDQYJKoZIhvcN\n"
    "AQEBBQADggEPADCCAQoCggEBAPtZK0tkUIkCFtmbAGnqZQS98NsOFPvPReul/+m7\n"
    "VrBWoxwM4OXdFkexCCkD1SQJWk/opvLPbBiytuEAI9Jnp2fP0bn3S7KNKeYU5N0E\n"
    "Dhewwq+Fuh4ULBQQbJKeATIIbVlAxMC3HRKgqMdED5EytJOd1r+o80D6OXH0gUsA\n"
    "yp3Fqtna11NL5/8rWX54bim3zfWsJ2RkRHrPihn6GE2muvTW9xXOJ5s4mKJSzAul\n"
    "2C14Vw6s0KcZ3gmEEG2UheCTYwi/QIivevdfAz7JlATruVeSsZ5pt8yz1npwexwA\n"
    "wlecdmKZbVHvfVLKe1bmRJC5E1t7u3gTO5T6/W93QchC2qMCAwEAAaNzMHEwGgYD\n"
    "VR0RBBMwEYIJbG9jYWxob3N0hwR/AAABMBMGA1UdJQQMMAoGCCsGAQUFBwMBMB0G\n"
    "A1UdDgQWBBS5iftCI6Oms61yZiJ0FSvpIqo88TAfBgNVHSMEGDAWgBSEkRlAytVb\n"
    "VQj//h8TjGHlz7683TANBgkqhkiG9w0BAQsFAAOCAQEAduKJsbYvrMY75t5ytaFS\n"
    "VKKlZunGp77U63C0KbEoSoVPrVYyW6jlpm1vCGZVLbHooBgBKyBrVIRnY5qj4vb3\n"
    "IypZCjudatbOaGEvTQPVBKE64c2bmTWNbuUSYyVsaC4BjiCr/rR/wsoobbchdl1L\n"
    "4QFbaQFbPoHtn5q6WX7KO+ESOCwov6JyZEwuZfDNUmwUBNn/aY8PPOtciVx14YLU\n"
    "j9uqUfKxkes0VT9+fV7tPfrMpKQ5V/Wr3azQBsxR+86Bbq+68V9r6LS3tbiTnZXv\n"
    "EW2qKp0NuQry5KUdymzAtQzZMHDK82ImRVtGJZgOXY0POsusYD9yCQITakoANiKa\n"
    "YQ==\n"
    "-----END CERTIFICATE-----\n";
static const char TEST_SERVER_KEY[] =
    "-----BEGIN PRIVATE KEY-----\n"
    "MIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQD7WStLZFCJAhbZ\n"
    "mwBp6mUEvfDbDhT7z0Xrpf/pu1awVqMcDODl3RZHsQgpA9UkCVpP6Kbyz2wYsrbh\n"
    "ACPSZ6dnz9G590uyjSnmFOTdBA4XsMKvhboeFCwUEGySngEyCG1ZQMTAtx0SoKjH\n"
    "RA+RMrSTnda/qPNA+jlx9IFLAMqdxarZ2tdTS+f/K1l+eG4pt831rCdkZER6z4oZ\n"
    "+hhNprr01vcVziebOJiiUswLpdgteFcOrNCnGd4JhBBtlIXgk2MIv0CIr3r3XwM+\n"
    "yZQE67lXkrGeabfMs9Z6cHscAMJXnHZimW1R731SyntW5kSQuRNbe7t4EzuU+v1v\n"
    "d0HIQtqjAgMBAAECggEAKAokY3YvfiPfD/spLbYxMXgwjjTIEvUJ5mgjRFCblqu2\n"
    "gBltGjEGA5Wn/yClK4Bx6pjdP4Dbb3PIvj8Pdc0dVeQ9PKqwXFkwe36Ilsy2kf+O\n"
    "g/eBlpkQDIIxSYnyFs5Q3Q78SNbiwrzlJhkpga/aJEnYk9+OIKO70vNoRVJy9H7f\n"
    "zwoZWGVuOa8lwYdVgXUEmW+7ZK1y1+6DDybl9PYNb+aiNRqcfrmVw6mEIjy8XnIB\n"
    "XQiQSo5KvSklNi4h9/8IArYoD9HiwEvg2LOXU/+UULPZIeZ3uYRdS3OlUH0MR7iY\n"
    "/BA//JoppZFkf1jWHUwVHXOTwSDvm4R5gvklPlgAwQKBgQD+tSwNjykYl46cTXzg\n"
    "A4BpY2gO2w2d6vP0tN+30Qzwgb/wvoCbAEeyq0yzAYid45lOwtOV/mfl6vhqkn6N\n"
    "lHekyn4qv4i6XM0L22Q1yxDxohtbOaGiKca+gyKJ/hYQPgO6xVpy1QsQRb61JISc\n"
    "Qy3P2nsUsmgj1FKbZTmdrTp4ZwKBgQD8n6I5UyxCk9CKkDIdIwQLWkByRggx5+d5\n"
    "/RXvmFu+JCFeuK44nMDsT1E8QgA6mlcXnvoODV1KbOrteU/WA4BgoMabn1HYrdQM\n"
    "EeCPq6i/2u4rryOnyEtIns8yu2HZabW/npbDPtmt/Ucpotn4lOU+9FUrqLdu8DoD\n"
    "TdqSEhOWZQKBgBQ0rST6OWlhBIgzwXdH79TsdOHQ0Ni5PdcoziKX6+3cbSydADjL\n"
    "oeRzoGcG9R6JYq0T2ZMplnZv2Hsj2fRDVeZ1xeKARUl7eSy6n82AqXxxvrfS75ac\n"
    "t85/Oqs1w+xP7x3O8Cjx66nDzqgyGG8JCUZW77KpoIdPHaqEMjjm+B97AoGBAKdW\n"
    "xwraAXOInpdqtQd/7mnmutH3ee41A6xW7XTso7jsDf7ErwNpMpJWaCVWQviOzCol\n"
    "cNZmG+n1BBmSRkQpxZw8Y9MqUfkKDHCCVxJUT0/nIeVl+mRl1RihufaNEWAHGhF4\n"
    "Z72loGQUZlM6QNDdMI3nI5PsCrY+Au+1XpdryfXRAoGALb3nHYGBFefMkklDi0gm\n"
    "TXCdgVG/+Zn+qCF4MLCzyUbtL9aLTrpbEKTAYnye83GCzrBl7RFDu6QJaZs3sJu1\n"
    "enakmGtDxMfi+HeD4A20MEYABf0WKDf84Utf7rbI+u/pz8sHPrZUHb7R43BaMrcv\n"
    "D/pFHUUQifCAueYIsrVz8vI=\n"
    "-----END PRIVATE KEY-----\n";


/* Test-only mTLS material: a CA, a localhost server cert,
   a client cert signed by the CA, and a self-signed client
   cert the server must reject. The keys protect nothing. */
static const char TEST_MTLS_CA_PEM[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIDGzCCAgOgAwIBAgIUYwwoCpTZWRkU+NkfCpCPxxlkCfUwDQYJKoZIhvcNAQEL\n"
    "BQAwHTEbMBkGA1UEAwwSRnJleWEgbVRMUyBUZXN0IENBMB4XDTI2MTIyMDEwNDEy\n"
    "MVoXDTM2MTIxNzEwNDEyMVowHTEbMBkGA1UEAwwSRnJleWEgbVRMUyBUZXN0IENB\n"
    "MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEApwTQ7ltdecZyYaGeU7vD\n"
    "LqNQZTGRV5HKoPeBrA0emD3bvGprHbaVJc8fo0HoXAIF0GTPlSef3N0wXE7ZKYwg\n"
    "Qnf5UDA7GUICN2d8ezlCK6Yg+itph6DQ1C+xKMq5IIrzd99Z651/KKDJbUnViCOe\n"
    "Mq9yd/Dah8zy6/jbQqr4YupG8AzsxjhFWZhwhhnsM8K3EFVsgpmhJPS/RusPmwUj\n"
    "Sx6UejpWzELNbdGNpvZrADXqy4p0vFAPGiReIDtk46OUYOVJpnVShVMHkJ5hh+BQ\n"
    "rkm49NgEgQsxeijF5r7OfFl2yUe4whGnKgy02LUPLgDoN3dApycRsiTjmkkVS/BE\n"
    "bQIDAQABo1MwUTAdBgNVHQ4EFgQUzzmRGWwsbhqcnpTcB5DrlxX6g00wHwYDVR0j\n"
    "BBgwFoAUzzmRGWwsbhqcnpTcB5DrlxX6g00wDwYDVR0TAQH/BAUwAwEB/zANBgkq\n"
    "hkiG9w0BAQsFAAOCAQEASJB26VnPnlPey5DLy4+cZFIO+4LQ5FJyJU3QzDvw0OG4\n"
    "eYH4XIBAKOzdwkVRArb6habIPSZkyghgnGAVff8SLPXUI0/euXAAE555q+D/DqXw\n"
    "x1yCtxZFy2KRyUBqCsCjmavokn5hjpKHzXZLb0Q8vDL8LZZl7wCVu36qVFZIaQGF\n"
    "0hGFCjECg25tMmRaAZ0wloqtLCF9amKuVVh8icrJag7KlBxFUhRMTAUEXpYxbUsR\n"
    "HxTg7ay4ZlkG51aCh6m38OsNtPzq0foW4GWObE5Bc7fyR0Z0j9ilpTcZ3G7jqWqK\n"
    "CarZNJOyJpLrDJpMXEGZVHYr+TkFk4lZS4uWqegv8w==\n"
    "-----END CERTIFICATE-----\n";
static const char TEST_MTLS_SERVER_PEM[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIDHTCCAgWgAwIBAgIUaNx51IitNQjfHbvV5BF5bHFeVOUwDQYJKoZIhvcNAQEL\n"
    "BQAwHTEbMBkGA1UEAwwSRnJleWEgbVRMUyBUZXN0IENBMB4XDTI2MTIyMDEwNDEy\n"
    "MloXDTM2MTIxNzEwNDEyMlowFDESMBAGA1UEAwwJbG9jYWxob3N0MIIBIjANBgkq\n"
    "hkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEAstTZxL7A95imJu39DtgDXlDkSGzU5DEh\n"
    "Fem5RUVL3nJ8w3BKvLy85AooA1NuXoJ3x+3hs2CE2SafV194QnobO/70RymEJN8M\n"
    "BBrwT1PZ14SZAXy5iD/1LbZ9SnPn9NEDFJFUD3kzoqd9Uhvf2RYBMA9/0iDbCQCu\n"
    "k7JnUnHoP80xtM52H2U+Dl5WY6fR5gn8T4DbA42xeTMdtoh6ZsEebJi+9PxJpswM\n"
    "4JNblZ+UFt1FawjNR+CHqh5+cjy6g7dDGzIIqIC+Tk4lF+raWeu/9tg7X8o9l1aM\n"
    "8iM98RAmw5dIpxF0VatBERhbBGpfbR9OrKQdnT3kbhEewdP5vgiv8wIDAQABo14w\n"
    "XDAaBgNVHREEEzARgglsb2NhbGhvc3SHBH8AAAEwHQYDVR0OBBYEFFLAgRA/ewZe\n"
    "h/nW8343s075Ak3SMB8GA1UdIwQYMBaAFM85kRlsLG4anJ6U3AeQ65cV+oNNMA0G\n"
    "CSqGSIb3DQEBCwUAA4IBAQCiQljFCbPz/1wRONVRaZ4KWxOIuq3CYRDiARg6FqW8\n"
    "E+JDt32qeY4UPhS0asEWrmb66BDvDdBbd8wECFi8FrCbuPGpetBk6XSI/SLOw4Ng\n"
    "12lF/dMwgyIgFTFhLCsw4+A9ghYioIhB0vTv2v85/zqQ0XkL0AU2zQRnKVO3qsrk\n"
    "tJ8jH49HKL+mcDuDFyIx7Dh6bkG1AkdAqjvuvbn5D5G9VL+QhO+26BUxx4FIDzL+\n"
    "E7spFxgYE3Z6tBicVG1jOgcGfBdr4AdnkoodPN6Zg3R80ahfcGmiNt3X1J+Ud3O5\n"
    "mC6Fdi+lBrg/tPFC3g+1/+VuGSLJuRqm7hFZ0vxlVTOl\n"
    "-----END CERTIFICATE-----\n";
static const char TEST_MTLS_SERVER_KEY[] =
    "-----BEGIN PRIVATE KEY-----\n"
    "MIIEvAIBADANBgkqhkiG9w0BAQEFAASCBKYwggSiAgEAAoIBAQCy1NnEvsD3mKYm\n"
    "7f0O2ANeUORIbNTkMSEV6blFRUvecnzDcEq8vLzkCigDU25egnfH7eGzYITZJp9X\n"
    "X3hCehs7/vRHKYQk3wwEGvBPU9nXhJkBfLmIP/Uttn1Kc+f00QMUkVQPeTOip31S\n"
    "G9/ZFgEwD3/SINsJAK6TsmdSceg/zTG0znYfZT4OXlZjp9HmCfxPgNsDjbF5Mx22\n"
    "iHpmwR5smL70/EmmzAzgk1uVn5QW3UVrCM1H4IeqHn5yPLqDt0MbMgiogL5OTiUX\n"
    "6tpZ67/22Dtfyj2XVozyIz3xECbDl0inEXRVq0ERGFsEal9tH06spB2dPeRuER7B\n"
    "0/m+CK/zAgMBAAECggEATPINozxqXf5120FCRa1HQcEvgEQnk+nZsQqIN5h57QQ4\n"
    "z4TU+4GACuSd09SFpC+h50ng96P7dU3LeLYw0fWlGzr3k1j3LUA1dNy8cn2DOVqp\n"
    "1Px7/fZ7AYjIPw1BDFMUbribQS8muwEzCG3K8qanqyy4FEsjw6th8lXsZApz4mMp\n"
    "GTQzDGnpLk1PiMJZV1S/5L9/e6pNHvZcGXvaKXIXbDElh4q37ug86cqpv5ofT5zt\n"
    "mLNFEmpfvVCz+3obxpJxSosF+wtlaVMSn5Gj1R/Yb7o+eDMiLSPBStKyJUl2aUn5\n"
    "ViLhrGXJKFjR+VwMlPW/OTmi4K9Dny2nog2L/O9bPQKBgQDdSwJkmURwV6IUli0h\n"
    "b8TaShW7y9bvSO8gr0WMbKaB1oI06QK5EifudMcH3sM9ohGztG9ypxpOSwsAeEe0\n"
    "s7DhV9ijphuWOPJJ+sGki9G0LAdJFIlwl0TeQ334Cx763gBxU1WbSh4RICZMBK9F\n"
    "YI0+4uwT4IxhY0wDaBUZYuh3BQKBgQDO4P6/MvgvfeiaOgEyBi1RZbcNacilJzJD\n"
    "FqsICeOf2PEEC+QSV831bnB2GerXZokFm7Ne2jW9CP1kb9vWL2bRyGTcSVzlQlfI\n"
    "4OLuDQAgW+JoO7SMVzpRfaBZJjnWqBMJ0hhsSWdX0mM0nTOkXCP+B9p4yprbtleK\n"
    "SIt1v1FMlwKBgB0uQPiHBXFS/Pp9+yGHnYuzbT5AWO1gzreepSspQKOqZ60WdNd2\n"
    "v3FAUOaGx3QfJPpvdqrFwkBEwQSk17/KWi686MJbqxOaGskKmfJaxaJek+9dF+qS\n"
    "5+/vMnM89C7ci25mMMmzcleLx8EKdRpO6xE51yuf1qMY9vMUDIQ2eLUJAoGAbZfn\n"
    "nCZGL/KFbF5aD8QR8dLufB6T+lmfWMcDZ8jFWwKz+y7JbaYyJ1iQHyBvthhNcjkf\n"
    "dpomabP/eFuBnB+UWoHMXJ5IpfLVSkdIME+Wx42ljQ5EASycalsgvNlxPnPfUg6I\n"
    "faUNKAr+HvtARkvBjWtfoynBi683BLyVlJT7XpUCgYBmoDunnffbFvx/YeLiybbC\n"
    "w7Nghixg2RKxte39nlTK4X9RHJ1aQOA/cdvRJDnyAneqynqOYEkdzWYxJPok1WdH\n"
    "I9oPh2X1yOqLvka2LyXcEQFad+uRPcqQoaaQn4Ehg/iXLzrVRRzHGKPpfUOzI9IW\n"
    "bGVS/LJoWHC2ycFupBNR0g==\n"
    "-----END PRIVATE KEY-----\n";
static const char TEST_MTLS_CLIENT_PEM[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIICuzCCAaMCFGjcedSIrTUI3x271eQReWxxXlTmMA0GCSqGSIb3DQEBCwUAMB0x\n"
    "GzAZBgNVBAMMEkZyZXlhIG1UTFMgVGVzdCBDQTAeFw0yNjEyMjAxMDQxMjJaFw0z\n"
    "NjEyMTcxMDQxMjJaMBcxFTATBgNVBAMMDGZyZXlhLWNsaWVudDCCASIwDQYJKoZI\n"
    "hvcNAQEBBQADggEPADCCAQoCggEBAKPEaDxdmVv71TOOdY6nkzvwuOEqFpUSqEtv\n"
    "aoiZ+AMgGncgo+rbeN0RGNvQrWRdn+53bbxGU4BE3PM7iwHK1K4MAO3gaceFODSJ\n"
    "ve0mwSJ43B1gZpbVH2l3cbqDkzoaYA5BKNHQDzNM1WiPS5ynDXgUf9zluj7M5a5C\n"
    "9fLnDOtX0dqqLYOu/PPh3wjimAoKW1/H2ih/el/pKS9oh6f8qSyG+Gwh7A3iXx/p\n"
    "tw/GvypF68csIFeEtv7+mso/znTsgYc/atn987JLfPalRz1iDGz4BumoE91j3eiK\n"
    "EWlW6isRhhgfMNEcuOWtADu4yEh1y8CkgZAgIXnfeDsX/a9fshECAwEAATANBgkq\n"
    "hkiG9w0BAQsFAAOCAQEAOya0psknXvz/ji4oIcVvOBxbQy4VvLm3xM8eVfmK2Tzj\n"
    "XQgBqqFIVB4zmLEgOWfxKukenIQNPqZKq7FjbSj14xH6nURUxbV0Z0ceL5XziHx7\n"
    "hNFURwwQobWBCMNQMbJxmVD6GgrvOnGDPwwv7DNophTdKiO6iSsWyIyJ287SD59D\n"
    "PVzBa5lNCBtmn8iUo+RQ2U+f5WE6AZnAPeW9Rq/tzcHk8D5oMH2e+yIkAS90q9MF\n"
    "ifue6ptbAfgYmhNlUAM8sZO+wQwq8VNNu8wHuyZGVZ+dmI/tHkJJggAW+3cLyOXv\n"
    "YrM3KqlhLGxNp/atc3hMmU2jL7W05b+JPil6C1dz6g==\n"
    "-----END CERTIFICATE-----\n";
static const char TEST_MTLS_CLIENT_KEY[] =
    "-----BEGIN PRIVATE KEY-----\n"
    "MIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQCjxGg8XZlb+9Uz\n"
    "jnWOp5M78LjhKhaVEqhLb2qImfgDIBp3IKPq23jdERjb0K1kXZ/ud228RlOARNzz\n"
    "O4sBytSuDADt4GnHhTg0ib3tJsEieNwdYGaW1R9pd3G6g5M6GmAOQSjR0A8zTNVo\n"
    "j0ucpw14FH/c5bo+zOWuQvXy5wzrV9Haqi2Drvzz4d8I4pgKCltfx9oof3pf6Skv\n"
    "aIen/KkshvhsIewN4l8f6bcPxr8qRevHLCBXhLb+/prKP8507IGHP2rZ/fOyS3z2\n"
    "pUc9Ygxs+AbpqBPdY93oihFpVuorEYYYHzDRHLjlrQA7uMhIdcvApIGQICF533g7\n"
    "F/2vX7IRAgMBAAECggEAC/VQDTRieeqCL3EUGXYYFLTnsx1hJ8KEgnmgxFfF2eiS\n"
    "ticugPxEr5PLhmWO+7iwcHfNDgXum/urTKGI7XkTnZ/nw3bzEmwiZge21CXTzYIY\n"
    "xJZg91uZnxhnOBDag9AgOno8klGIgpz2KlvoUAiMvbt1eLpXprVMgjSGhBWmBls1\n"
    "4xDQycMi/d5qHlyv6yufwaDY4L8Nktd8oLwB4vbvFPs3KxLyEm2s7Xp0RmbCdMEp\n"
    "OLuwnmJKAWA1AT+9OxOT3yiKsIbvRM4jkgL6cnz4xBy0mFj9+LnGFB9X8Ny1Ycyi\n"
    "ucbOzsfW4blGQ1BqOdetXxwmlEMi9NqUwhpuTFr79wKBgQDM9nYDtrbhLI41VH5B\n"
    "i7ZOzoocAWiXD8kRqLpqdR+en2e/0/aZCBrsEMe9Q96mPd7rw131/VBoFn9mGXKX\n"
    "4OzeSwue/LKIRqlyy59P1f2shlrZQp5+dQKvU7ixMgZ5O0MtDTi9aNZHa1QGjO/t\n"
    "QB81P7LJI/EA+OFgYlVxBcpYnwKBgQDMi+ZIULsw4c/TSDxPAwUsuyYf2y8M8AuU\n"
    "BhIyVKe0S5Mi94trjoaRWxM5b7umk8gfEweFGkGN3OdkwhgbcHYhthhckIXR+/DD\n"
    "oH7d/t4JBUSiFNTEXVi2prdSB2bJ+ofkxqpl8tiOVcaBxOUt1DZtDnbAjviTwlyB\n"
    "dm0YuT4HTwKBgAxTQdOFWEgAKukQFKuSYDsq9mkquIRlAZ1bPSKLuoQKZ+3ELE8V\n"
    "irDpbWl3PFtY2x/oVq0lN4Ga4LxeCWMStovDjYZZAc9qGGR71C+z2ZZXWf04oVlP\n"
    "ZgLvEOsu6+68XpTF98SEGmafEKV4MjFdKsND+ldYHvUFAmCOaT7rrzhXAoGADptO\n"
    "7osVUwBNHwFhjSLiE7epmUzFp17c9M0aL43sC+v5rd2Pjza2VVrznH5mIBcdi1qI\n"
    "hvDBDahgvck+f3cgeHfQdYu8gqpDHzUu2huBL5O4uvpR11PzKdft72Wn6XSCj8vA\n"
    "D1ewLzng2xN8ajFlUZRe1pFfHu4aPQR/9ewEifECgYEAty1tiH6vmahRfrrdKUzt\n"
    "dYBvUY2cZclLQGVrjYNrYm2FnjnfoVEufc1PmHp79FAAoDGAGzbXOUcB89ijvsoG\n"
    "wtKJ+a1/NvqihiCuAGJ+EaQR3G9LXptFXJ7i/hG9bnuvwVy/1ojJqFdvxwkgvJe0\n"
    "wAV5R2wMqFqDo9iH83BfwLs=\n"
    "-----END PRIVATE KEY-----\n";
static const char TEST_MTLS_OTHER_PEM[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIDDzCCAfegAwIBAgIUDvYcX+H+8JF3t9RlpMptSH4kvaMwDQYJKoZIhvcNAQEL\n"
    "BQAwFzEVMBMGA1UEAwwMb3RoZXItY2xpZW50MB4XDTI2MTIyMDEwNDEyM1oXDTM2\n"
    "MTIxNzEwNDEyM1owFzEVMBMGA1UEAwwMb3RoZXItY2xpZW50MIIBIjANBgkqhkiG\n"
    "9w0BAQEFAAOCAQ8AMIIBCgKCAQEAmLL0CeDL5p+T+inr0lAvJCXGoEImsJnYc9BY\n"
    "pktRM1HXfwgjQkhObx8cl3+7x6YjLuILTIsioMXH6L9ufGLe7hkzw4BfLZjsv7Fj\n"
    "rWLGwpAgPD2mMTGi/uwYWpcefnDkpDXSeItNrCxJqKCNimY6xTiIZD1bf0yB9qbu\n"
    "PP+4//0GM+RReBscMAmZe3NKDFSFku342/H+kCAVpzTsdk3K6L6zFR/t+XLVNk0i\n"
    "qbyy0Ug/xGYZQ3UbAqcidv4AX9egJO+cyld1nUXooDbKxlb/35uCxIK977oEmG6T\n"
    "pLSYwmn3zSlw/4VYLllnUOPkf+BH3AUtwKl7SBxCb/NeSd7R2wIDAQABo1MwUTAd\n"
    "BgNVHQ4EFgQUkl1VNYBwTkY7s3QyUuSKhML7XxkwHwYDVR0jBBgwFoAUkl1VNYBw\n"
    "TkY7s3QyUuSKhML7XxkwDwYDVR0TAQH/BAUwAwEB/zANBgkqhkiG9w0BAQsFAAOC\n"
    "AQEATJPLzBhbj2YL5k1QDmvOoB1eBne4UR/nd6Aq8xbIqA2h7MqvVU8cmDdKS7I+\n"
    "BhE1Cs7FyAYX7/1iB55ZL2ROZyQuUK0P3wWCL47fiSRS9ARNQ140j3TJSl7K2Fww\n"
    "/P0awluyMJO5olShMn7+mW2t2LCjLZY/ukBo71JIiRFLz47481G5kVf9eK+oQ9JW\n"
    "BeUiU56bmjkRDd5V/pxRmQDfjYU2p3ReZv3DFxPvI9Rq/IXtO7Ns8uLH1Q2wlBoa\n"
    "fGnIyFohAif/iRIVSbBzOvbFZHhPvy6sNoqiXiDUp7Pxs3vtb3ExPyeL1VhEM/2L\n"
    "BEHGj1/OKT3BbKfpaXpg9b86EA==\n"
    "-----END CERTIFICATE-----\n";
static const char TEST_MTLS_OTHER_KEY[] =
    "-----BEGIN PRIVATE KEY-----\n"
    "MIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQCYsvQJ4Mvmn5P6\n"
    "KevSUC8kJcagQiawmdhz0FimS1EzUdd/CCNCSE5vHxyXf7vHpiMu4gtMiyKgxcfo\n"
    "v258Yt7uGTPDgF8tmOy/sWOtYsbCkCA8PaYxMaL+7Bhalx5+cOSkNdJ4i02sLEmo\n"
    "oI2KZjrFOIhkPVt/TIH2pu48/7j//QYz5FF4GxwwCZl7c0oMVIWS7fjb8f6QIBWn\n"
    "NOx2TcrovrMVH+35ctU2TSKpvLLRSD/EZhlDdRsCpyJ2/gBf16Ak75zKV3WdReig\n"
    "NsrGVv/fm4LEgr3vugSYbpOktJjCaffNKXD/hVguWWdQ4+R/4EfcBS3AqXtIHEJv\n"
    "815J3tHbAgMBAAECggEAMko9tUMj5ECKK8nCsPFXlUAbuowO0frZHstvZtVHWO+L\n"
    "WXsEob/OlSpZ8EtRPN+qlrY7omnwbaK1xCHH8Y9efGwwcCLHNe03i6qQeXoem9V7\n"
    "yFtFcM44MFzxaGR81oe3xZ00RB8c5adwWukFtJ8Wm/2SbfEHQVWhN+qia9SMyUG5\n"
    "jxm6bUACn28cb38/T2GbGkM8eb4b5ErHD0UXUYSbcGUCPTXUh0rdA378QhB+UwjO\n"
    "Q1vazEVedEWR+02Cd0qOnCX25FmtsDOeaXe+APNM2/nstBU4XdA23fsHuS1VnIzu\n"
    "uJgWCRCda058LpA9g12sZErSNIqNeh7lCUvoNXwAAQKBgQDLpSGkvkLnAz4cFK3L\n"
    "ez+pdHL0ifvXYuBvriKSSo6YcZD9hYA8rEaxfx4OFEV6TGP+0RU4R2RmD5Od7kJ+\n"
    "KXOHQK1Ngp9QIPZ/Ivfl/o6FNAiHCnxQgoCB0Ow2aqWDAPHq4PmSAmS/EtXT5qs8\n"
    "1fPmCBa3p8HfVHWwNBQ9JoDoAQKBgQC/9NFdISVBhEIlLMDDqMq5oUB83C2wWiUi\n"
    "uPmanUcb0tUOKEsI0dQ5jwAFMzQJmqFwcEEmWBoRcWpbuSFAfrqP/N/5AIx5oFnd\n"
    "qcTIZsuKnpbdk6swqgoDRnFoLv4FIOSntaRn/Tz8mG5sKuFoPNzS6FdTwaYdUdHZ\n"
    "TPCSCPBZ2wKBgAPXNW8592EL+pvk9/IifOzhOVnLUGibgMgabKR9q3rMiYN+hRCf\n"
    "3yVx1EtHrpfD4Q7pOpE5J3eVS59q4u4mMfuXCK2xjPeh54Q2UJ6R0nZIqPCDDh0m\n"
    "mO3Z1tqf4Ec8OVPIsmxCh0vjOw0oCIq5LkRkWqlUDJ/9o8qS8N7GXyABAoGBAJtA\n"
    "2WzneAiLfiwvDCG0DXMiFtRmCJYP8uUokskY2ACK/0MaF8YkX+/F1xBdn4L9DAGy\n"
    "6R6oNz1Qa+OP0nMljKMUtdnhNbzRkp2Tx9MGQS32orLH0rfjb4HCocrP5ygiuI1k\n"
    "fnqU+ZSbfQQDkpgKUdhLjwXxI/emy4Fjl1el3y/tAoGAYQgH0PK/le63nMQVwWGT\n"
    "WifInFQeNb8RZzIiKmTtrkhN0SKZLgEC94TfJDzEGbdh7OmPYGkGt51PTnjz4CNM\n"
    "2BmzoaBxiWWDE4U8Dl7QWg6sS9fn97khTy1YPNMQl/L3khtLiIUx4ifTPQqUdqzm\n"
    "2gUdf8I60X7WqcCF7yAFYb8=\n"
    "-----END PRIVATE KEY-----\n";

typedef struct {
    TestSocket listener;
    int port;
    int connections; /* accept exactly this many, then exit */
    int use_tls;
    const char *response;
    /* Scripted mode: responses[i] answers connection i, and
       every request head and body is appended to captured,
       separated by a line of '=' characters, so tests assert
       exactly what the client sent on each hop. */
    const char *const *responses;
    char captured[16384];
    size_t captured_length;
    /* CONNECT relay mode: answer CONNECT with 200 and relay
       bytes to relay_port until either side closes. With
       use_tls set, the CONNECT arrives inside TLS (an
       https:// proxy) and the relay carries the origin TLS
       stream. */
    int relay_port;
    /* SOCKS5 mode: scripted greeting/auth/CONNECT, then
       relay to relay_port. socks_method_reply -1 echoes the
       offered method; 0xFF rejects it. Captured holds the
       greeting, auth, and CONNECT bytes verbatim. */
    int socks;
    int socks_method_reply;
    int socks_auth_status;
    int socks_reply_code;
    /* Timeout modes: delay before the plain response, or
       trickle it one byte at a time so read inactivity
       never fires but a total deadline must. */
    int response_delay_ms;
    int trickle;
    /* Binary response for content-encoding tests: sent
       verbatim instead of the scripted text response. */
    const char *binary_response;
    size_t binary_response_length;
    /* mTLS mode: present the mTLS server cert and require a
       client certificate signed by the mTLS CA. */
    int require_client_cert;
    /* HTTP/2 mode: nghttp2 server, h2c prior knowledge on a
       plain socket or ALPN h2 inside TLS. */
    int use_h2;
    /* Wait bounds in milliseconds; 0 selects the defaults
       below. The bounds teeth test sets short values so a
       missing or silent client is proven to release the
       server thread instead of hanging the suite. */
    int accept_timeout_ms;
    int io_timeout_ms;
    /* Written by the server thread, read after the join (or
       by the bounded join while polling done). accepted
       counts completed accepts; accept_timed_out records
       that an expected connection never arrived, which the
       join reports as a failure with the counts instead of
       blocking forever. */
    volatile int done;
    volatile int accepted;
    volatile int accept_timed_out;
} TestServer;

/* Every wait in this fixture is bounded. The suite normally
   finishes in seconds (tens of seconds on Windows); a
   client that never connects, connects and goes silent, or
   trickles forever must fail one named test fast, never
   consume the whole 300 second Bazel budget in silence.
   The accept bound covers compiling and running the client
   program plus name resolution before it connects; the I/O
   bound covers one request, handshake, or relay session on
   an established connection; the join bound is a backstop
   above both; the watchdog bounds a client stuck inside
   run_source, where no server wait is involved. */
#define TEST_ACCEPT_TIMEOUT_MS 30000
#define TEST_IO_TIMEOUT_MS 15000
#define TEST_SESSION_TIMEOUT_MS 45000
#define TEST_JOIN_TIMEOUT_MS 60000
#define TEST_WATCHDOG_TIMEOUT_MS 120000

static int64_t test_now_ms(void) {
#if defined(_WIN32)
    return (int64_t)GetTickCount64();
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
#endif
}

static int test_accept_timeout_ms(const TestServer *server) {
    return server->accept_timeout_ms > 0
               ? server->accept_timeout_ms
               : TEST_ACCEPT_TIMEOUT_MS;
}

static int test_io_timeout_ms(const TestServer *server) {
    return server->io_timeout_ms > 0 ? server->io_timeout_ms
                                     : TEST_IO_TIMEOUT_MS;
}

static void test_sleep_ms(int ms) {
#if defined(_WIN32)
    Sleep((DWORD)ms);
#else
    struct timespec delay;
    delay.tv_sec = ms / 1000;
    delay.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&delay, NULL);
#endif
}

static void capture_request(TestServer *server, const char *data,
                            size_t length) {
    size_t room = sizeof server->captured - 1 -
                  server->captured_length;
    if (length > room) {
        length = room;
    }
    memcpy(server->captured + server->captured_length, data, length);
    server->captured_length += length;
    server->captured[server->captured_length] = '\0';
}

static void test_close(TestSocket sock) {
#if defined(_WIN32)
    closesocket(sock);
#else
    close(sock);
#endif
}

/* Bounds one blocking send or receive. Re-armed with the
   time left before deadline-bound loops so a trickling
   peer cannot extend the total wait. */
static void test_set_timeouts(TestSocket sock, int timeout_ms) {
    if (timeout_ms < 1) {
        timeout_ms = 1;
    }
#if defined(_WIN32)
    {
        DWORD value = (DWORD)timeout_ms;
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO,
                   (const char *)&value, sizeof value);
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO,
                   (const char *)&value, sizeof value);
    }
#else
    {
        struct timeval value;
        value.tv_sec = timeout_ms / 1000;
        value.tv_usec = (timeout_ms % 1000) * 1000;
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &value,
                   sizeof value);
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &value,
                   sizeof value);
    }
#endif
}

/* Waits until sock is readable (want_write 0) or writable
   (want_write 1), no later than deadline_ms on the
   test_now_ms scale. Returns 1 ready, 0 on timeout. */
static int test_wait_ready(TestSocket sock, int want_write,
                           int64_t deadline_ms) {
    for (;;) {
        fd_set set;
        struct timeval timeout;
        int64_t left = deadline_ms - test_now_ms();
        int ready;
        if (left <= 0) {
            return 0;
        }
        FD_ZERO(&set);
        FD_SET(sock, &set);
        timeout.tv_sec = (long)(left / 1000);
        timeout.tv_usec = (long)(left % 1000) * 1000;
#if defined(_WIN32)
        ready = select(0, want_write ? NULL : &set,
                       want_write ? &set : NULL, NULL, &timeout);
#else
        ready = select(sock + 1, want_write ? NULL : &set,
                       want_write ? &set : NULL, NULL, &timeout);
        if (ready < 0 && errno == EINTR) {
            continue;
        }
#endif
        return ready > 0;
    }
}

static void test_set_blocking(TestSocket sock, int blocking) {
#if defined(_WIN32)
    u_long mode = blocking ? 0 : 1;
    ioctlsocket(sock, FIONBIO, &mode);
#else
    int flags = fcntl(sock, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(sock, F_SETFL,
              blocking ? flags & ~O_NONBLOCK : flags | O_NONBLOCK);
    }
#endif
}

/* Connects with a deadline, then restores blocking mode
   with the I/O timeouts armed. A loopback connect to a
   listening socket completes at once; the deadline only
   fires when the peer is not really there. */
static int test_connect_timeout(TestSocket sock,
                                const struct sockaddr *address,
                                socklen_t length, int timeout_ms) {
    int64_t deadline = test_now_ms() + timeout_ms;
    test_set_blocking(sock, 0);
    if (connect(sock, address, length) != 0) {
        int in_progress;
        int error = 0;
        socklen_t error_length = sizeof error;
#if defined(_WIN32)
        in_progress = WSAGetLastError() == WSAEWOULDBLOCK;
#else
        in_progress = errno == EINPROGRESS;
#endif
        if (!in_progress || !test_wait_ready(sock, 1, deadline) ||
            getsockopt(sock, SOL_SOCKET, SO_ERROR,
#if defined(_WIN32)
                       (char *)&error,
#else
                       &error,
#endif
                       &error_length) != 0 ||
            error != 0) {
            return 0;
        }
    }
    test_set_blocking(sock, 1);
    test_set_timeouts(sock, TEST_IO_TIMEOUT_MS);
    return 1;
}

/* Accepts one connection, waiting no longer than
   timeout_ms. Returns TEST_INVALID_SOCKET on timeout so
   the server thread exits and the join can name the
   missing connection instead of hanging in accept. */
static TestSocket test_accept_timeout(TestSocket listener,
                                      int timeout_ms,
                                      int io_timeout_ms) {
    TestSocket client;
    if (!test_wait_ready(listener, 0,
                         test_now_ms() + timeout_ms)) {
        return TEST_INVALID_SOCKET;
    }
    client = accept(listener, NULL, NULL);
    if (client != TEST_INVALID_SOCKET) {
        test_set_timeouts(client, io_timeout_ms);
    }
    return client;
}

static int test_send_all(TestSocket sock, const char *data,
                         size_t length) {
    size_t sent = 0;
    int64_t deadline = test_now_ms() + TEST_IO_TIMEOUT_MS;
    while (sent < length) {
        int chunk;
        if (test_now_ms() >= deadline) {
            return 0;
        }
        chunk = (int)send(sock, data + sent, (int)(length - sent),
                          0);
        if (chunk < 0) {
            int would_block;
#if defined(_WIN32)
            would_block = WSAGetLastError() == WSAEWOULDBLOCK;
#else
            would_block = errno == EAGAIN || errno == EWOULDBLOCK;
#endif
            if (would_block &&
                test_wait_ready(sock, 1, deadline)) {
                continue;
            }
            return 0;
        }
        if (chunk == 0) {
            return 0;
        }
        sent += (size_t)chunk;
    }
    return 1;
}

static int test_recv_exact(TestSocket sock, unsigned char *data,
                           size_t length) {
    size_t got = 0;
    int64_t deadline = test_now_ms() + TEST_IO_TIMEOUT_MS;
    while (got < length) {
        int chunk;
        int64_t left = deadline - test_now_ms();
        if (left <= 0) {
            return 0;
        }
        test_set_timeouts(sock, (int)left);
        chunk =
            (int)recv(sock, (char *)data + got, (int)(length - got),
                      0);
        if (chunk <= 0) {
            return 0;
        }
        got += (size_t)chunk;
    }
    return 1;
}

/* TLS bio with a total session deadline: the socket
   timeout bounds one send or receive, and the deadline
   bounds the handshake and request together, so a peer
   trickling one record at a time cannot hold the server
   thread past the session bound. */
typedef struct {
    TestSocket sock;
    int64_t deadline_ms;
    /* Set when the relay or HTTP/2 path switches the socket
       to nonblocking. On a blocking socket would-block
       means the I/O timeout fired, so the bio fails the
       operation instead of asking mbedTLS to spin-retry;
       on a nonblocking socket it is genuine backpressure
       and the caller waits in select. */
    int nonblocking;
} TlsBio;

static int tls_bio_arm(TlsBio *bio) {
    int64_t left = bio->deadline_ms - test_now_ms();
    if (left <= 0) {
        return 0;
    }
    test_set_timeouts(bio->sock,
                      left > TEST_IO_TIMEOUT_MS
                          ? TEST_IO_TIMEOUT_MS
                          : (int)left);
    return 1;
}

static int tls_send(void *context, const unsigned char *data,
                    size_t length) {
    TlsBio *bio = (TlsBio *)context;
    TestSocket sock = bio->sock;
    int sent;
    if (!tls_bio_arm(bio)) {
        return MBEDTLS_ERR_NET_SEND_FAILED;
    }
    sent = (int)send(sock, (const char *)data, (int)length, 0);
    if (sent < 0) {
        int would_block;
#if defined(_WIN32)
        would_block = WSAGetLastError() == WSAEWOULDBLOCK;
#else
        would_block = errno == EAGAIN || errno == EWOULDBLOCK;
#endif
        if (would_block && bio->nonblocking) {
            return MBEDTLS_ERR_SSL_WANT_WRITE;
        }
        return MBEDTLS_ERR_NET_SEND_FAILED;
    }
    return sent;
}

static int tls_recv(void *context, unsigned char *data,
                    size_t length) {
    TlsBio *bio = (TlsBio *)context;
    TestSocket sock = bio->sock;
    int got;
    if (!tls_bio_arm(bio)) {
        return MBEDTLS_ERR_NET_RECV_FAILED;
    }
    got = (int)recv(sock, (char *)data, (int)length, 0);
    if (got < 0) {
        int would_block;
#if defined(_WIN32)
        would_block = WSAGetLastError() == WSAEWOULDBLOCK;
#else
        would_block = errno == EAGAIN || errno == EWOULDBLOCK;
#endif
        if (would_block && bio->nonblocking) {
            return MBEDTLS_ERR_SSL_WANT_READ;
        }
        return MBEDTLS_ERR_NET_RECV_FAILED;
    }
    return got;
}

static int test_ssl_write_all(mbedtls_ssl_context *ssl,
                              const char *data, size_t length) {
    size_t sent = 0;
    int64_t deadline = test_now_ms() + TEST_IO_TIMEOUT_MS;
    while (sent < length) {
        int code = mbedtls_ssl_write(
            ssl, (const unsigned char *)data + sent, length - sent);
        if (code == MBEDTLS_ERR_SSL_WANT_READ ||
            code == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (test_now_ms() >= deadline) {
                return 0;
            }
            test_sleep_ms(1);
            continue;
        }
        if (code <= 0) {
            return 0;
        }
        sent += (size_t)code;
    }
    return 1;
}

static void serve_h2_session(TestServer *server, TestSocket client,
                             mbedtls_ssl_context *ssl,
                             TlsBio *bio);

static void serve_one_tls(TestServer *server, TestSocket client) {
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_x509_crt cert;
    mbedtls_x509_crt client_ca;
    mbedtls_pk_context key;
    mbedtls_ssl_config config;
    mbedtls_ssl_context ssl;
    TlsBio bio;
    char request[4096];
    size_t used = 0;
    bio.sock = client;
    bio.deadline_ms = test_now_ms() + TEST_SESSION_TIMEOUT_MS;
    bio.nonblocking = 0;
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_x509_crt_init(&cert);
    mbedtls_x509_crt_init(&client_ca);
    mbedtls_pk_init(&key);
    mbedtls_ssl_config_init(&config);
    mbedtls_ssl_init(&ssl);
    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy,
                              (const unsigned char *)"freya-test",
                              10) != 0 ||
        mbedtls_x509_crt_parse(
            &cert,
            (const unsigned char *)(server->require_client_cert
                                        ? TEST_MTLS_SERVER_PEM
                                        : TEST_SERVER_PEM),
            strlen(server->require_client_cert
                       ? TEST_MTLS_SERVER_PEM
                       : TEST_SERVER_PEM) +
                1) != 0 ||
        mbedtls_pk_parse_key(
            &key,
            (const unsigned char *)(server->require_client_cert
                                        ? TEST_MTLS_SERVER_KEY
                                        : TEST_SERVER_KEY),
            strlen(server->require_client_cert
                       ? TEST_MTLS_SERVER_KEY
                       : TEST_SERVER_KEY) +
                1,
            NULL, 0, mbedtls_ctr_drbg_random, &drbg) != 0 ||
        mbedtls_ssl_config_defaults(&config, MBEDTLS_SSL_IS_SERVER,
                                    MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        goto done;
    }
    mbedtls_ssl_conf_rng(&config, mbedtls_ctr_drbg_random, &drbg);
    if (server->use_h2) {
        static const char *alpn[] = {"h2", "http/1.1", NULL};
        mbedtls_ssl_conf_alpn_protocols(&config, alpn);
    }
    if (server->require_client_cert) {
        if (mbedtls_x509_crt_parse(
                &client_ca,
                (const unsigned char *)TEST_MTLS_CA_PEM,
                strlen(TEST_MTLS_CA_PEM) + 1) != 0) {
            goto done;
        }
        mbedtls_ssl_conf_ca_chain(&config, &client_ca, NULL);
        mbedtls_ssl_conf_authmode(&config,
                                  MBEDTLS_SSL_VERIFY_REQUIRED);
    }
    if (mbedtls_ssl_conf_own_cert(&config, &cert, &key) != 0 ||
        mbedtls_ssl_setup(&ssl, &config) != 0) {
        goto done;
    }
    mbedtls_ssl_set_bio(&ssl, &bio, tls_send, tls_recv, NULL);
    if (mbedtls_ssl_handshake(&ssl) != 0) {
        goto done; /* wrong-CA clients abort here; expected */
    }
    if (server->use_h2) {
        serve_h2_session(server, client, &ssl, &bio);
        goto done;
    }
    while (used + 1 < sizeof request) {
        int got = mbedtls_ssl_read(
            &ssl, (unsigned char *)request + used,
            sizeof request - used - 1);
        if (got <= 0) {
            break;
        }
        used += (size_t)got;
        request[used] = '\0';
        if (strstr(request, "\r\n\r\n") != NULL) {
            break;
        }
    }
    capture_request(server, request, used);
    capture_request(server, "\n=====\n", 7);
    if (server->relay_port != 0 &&
        strncmp(request, "CONNECT ", 8) == 0) {
        /* https:// proxy: answer CONNECT inside the proxy TLS
           session, then relay the origin TLS stream between
           the session and the origin socket. */
        TestSocket origin = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in address;
        static const char established[] =
            "HTTP/1.1 200 Connection Established\r\n\r\n";
        if (origin == TEST_INVALID_SOCKET) {
            goto done;
        }
        memset(&address, 0, sizeof address);
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(0x7f000001u);
        address.sin_port =
            htons((unsigned short)server->relay_port);
        if (!test_connect_timeout(
                origin, (struct sockaddr *)&address,
                sizeof address, TEST_IO_TIMEOUT_MS) ||
            !test_ssl_write_all(&ssl, established,
                                sizeof established - 1)) {
            test_close(origin);
            goto done;
        }
        test_set_blocking(client, 0);
        bio.nonblocking = 1;
        test_set_blocking(origin, 0);
        for (;;) {
            fd_set readable;
            struct timeval timeout;
            int ready;
            int64_t left = bio.deadline_ms - test_now_ms();
            if (left <= 0) {
                break;
            }
            FD_ZERO(&readable);
            FD_SET(client, &readable);
            FD_SET(origin, &readable);
            timeout.tv_sec = left > 10000 ? 10 : (long)(left / 1000);
            timeout.tv_usec =
                left > 10000 ? 0 : (long)(left % 1000) * 1000;
#if defined(_WIN32)
            ready = select(0, &readable, NULL, NULL, &timeout);
#else
            ready = select(
                (client > origin ? client : origin) + 1, &readable,
                NULL, NULL, &timeout);
#endif
            if (ready <= 0 &&
                mbedtls_ssl_check_pending(&ssl) == 0) {
                break;
            }
            if (FD_ISSET(origin, &readable)) {
                char buffer[8192];
                int got =
                    (int)recv(origin, buffer, sizeof buffer, 0);
                if (got == 0) {
                    break;
                }
                if (got > 0 &&
                    !test_ssl_write_all(&ssl, buffer,
                                        (size_t)got)) {
                    break;
                }
            }
            if (FD_ISSET(client, &readable) ||
                mbedtls_ssl_check_pending(&ssl) > 0) {
                char buffer[8192];
                int got = mbedtls_ssl_read(
                    &ssl, (unsigned char *)buffer, sizeof buffer);
                if (got == MBEDTLS_ERR_SSL_WANT_READ ||
                    got == MBEDTLS_ERR_SSL_WANT_WRITE) {
                    continue;
                }
                if (got <= 0 ||
                    !test_send_all(origin, buffer, (size_t)got)) {
                    break;
                }
            }
        }
        test_close(origin);
        goto done;
    }
    test_ssl_write_all(&ssl, server->response,
                       strlen(server->response));
    mbedtls_ssl_close_notify(&ssl);
done:
    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&config);
    mbedtls_pk_free(&key);
    mbedtls_x509_crt_free(&client_ca);
    mbedtls_x509_crt_free(&cert);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&entropy);
}

/* Reads one request head plus its Content-Length body.
   One receive waits at most io_timeout_ms and the whole
   request at most the session bound, so a silent or
   trickling client releases the server thread. */
static size_t read_request(TestSocket client, char *request,
                           size_t capacity, int io_timeout_ms) {
    size_t used = 0;
    size_t body_wanted = 0;
    char *head_end = NULL;
    int64_t deadline = test_now_ms() + TEST_SESSION_TIMEOUT_MS;
    while (used + 1 < capacity) {
        int got;
        int64_t left = deadline - test_now_ms();
        if (left <= 0) {
            break;
        }
        test_set_timeouts(client, left > io_timeout_ms
                                      ? io_timeout_ms
                                      : (int)left);
        got = (int)recv(client, request + used,
                        (int)(capacity - used - 1), 0);
        if (got <= 0) {
            break;
        }
        used += (size_t)got;
        request[used] = '\0';
        if (head_end == NULL) {
            head_end = strstr(request, "\r\n\r\n");
            if (head_end != NULL) {
                const char *length_at =
                    strstr(request, "Content-Length:");
                if (length_at == NULL) {
                    length_at = strstr(request, "content-length:");
                }
                if (length_at != NULL) {
                    body_wanted =
                        (size_t)strtol(length_at + 15, NULL, 10);
                }
            }
        }
        if (head_end != NULL &&
            used >= (size_t)(head_end + 4 - request) + body_wanted) {
            break;
        }
    }
    return used;
}

static void serve_one_plain(TestServer *server, TestSocket client,
                            int index) {
    char request[8192];
    size_t used = read_request(client, request, sizeof request,
                               test_io_timeout_ms(server));
    const char *response = server->response;
    capture_request(server, request, used);
    capture_request(server, "\n=====\n", 7);
    if (server->responses != NULL) {
        response = server->responses[index];
    }
    if (server->binary_response != NULL) {
        test_send_all(client, server->binary_response,
                      server->binary_response_length);
        return;
    }
    if (server->response_delay_ms > 0) {
        test_sleep_ms(server->response_delay_ms);
    }
    if (server->trickle) {
        size_t i;
        for (i = 0; response[i] != '\0'; i++) {
            if (!test_send_all(client, response + i, 1)) {
                return;
            }
            test_sleep_ms(30);
        }
        return;
    }
    test_send_all(client, response, strlen(response));
}

static TestSocket test_connect_origin(int port) {
    TestSocket origin = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in address;
    if (origin == TEST_INVALID_SOCKET) {
        return TEST_INVALID_SOCKET;
    }
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(0x7f000001u);
    address.sin_port = htons((unsigned short)port);
    if (!test_connect_timeout(origin,
                              (struct sockaddr *)&address,
                              sizeof address,
                              TEST_IO_TIMEOUT_MS)) {
        test_close(origin);
        return TEST_INVALID_SOCKET;
    }
    return origin;
}

/* Relays until either side closes, ten idle seconds pass,
   or the session bound expires, whichever comes first. */
static void relay_sockets(TestSocket client, TestSocket origin) {
    int64_t deadline = test_now_ms() + TEST_SESSION_TIMEOUT_MS;
    for (;;) {
        fd_set readable;
        struct timeval timeout;
        int ready;
        int64_t left = deadline - test_now_ms();
        if (left <= 0) {
            break;
        }
        FD_ZERO(&readable);
        FD_SET(client, &readable);
        FD_SET(origin, &readable);
        timeout.tv_sec = left > 10000 ? 10 : (long)(left / 1000);
        timeout.tv_usec =
            left > 10000 ? 0 : (long)(left % 1000) * 1000;
#if defined(_WIN32)
        ready = select(0, &readable, NULL, NULL, &timeout);
#else
        ready = select((client > origin ? client : origin) + 1,
                       &readable, NULL, NULL, &timeout);
#endif
        if (ready <= 0) {
            break;
        }
        if (FD_ISSET(client, &readable)) {
            char buffer[8192];
            int got = (int)recv(client, buffer, sizeof buffer, 0);
            if (got <= 0 ||
                !test_send_all(origin, buffer, (size_t)got)) {
                break;
            }
        }
        if (FD_ISSET(origin, &readable)) {
            char buffer[8192];
            int got = (int)recv(origin, buffer, sizeof buffer, 0);
            if (got <= 0 ||
                !test_send_all(client, buffer, (size_t)got)) {
                break;
            }
        }
    }
}

/* SOCKS5 proxy: records the greeting, auth, and CONNECT
   bytes, answers per the script fields, and relays to the
   origin. The bound address in the reply is 127.0.0.1:0. */
static void serve_socks(TestServer *server, TestSocket client) {
    unsigned char greeting[3];
    unsigned char reply[10];
    int method;
    if (!test_recv_exact(client, greeting, 3)) {
        return;
    }
    capture_request(server, (const char *)greeting, 3);
    method = server->socks_method_reply >= 0
                 ? server->socks_method_reply
                 : greeting[2];
    reply[0] = 5;
    reply[1] = (unsigned char)method;
    test_send_all(client, (const char *)reply, 2);
    if (method == 0xFF) {
        return;
    }
    if (method == 2) {
        unsigned char head[2];
        unsigned char rest[512];
        size_t rest_length;
        if (!test_recv_exact(client, head, 2)) {
            return;
        }
        capture_request(server, (const char *)head, 2);
        rest_length = head[1];
        if (!test_recv_exact(client, rest, rest_length + 1)) {
            return;
        }
        capture_request(server, (const char *)rest, rest_length + 1);
        rest_length += rest[rest_length];
        if (!test_recv_exact(client, rest + head[1] + 1,
                             rest_length - head[1])) {
            return;
        }
        capture_request(server, (const char *)rest + head[1] + 1,
                        rest_length - head[1]);
        reply[0] = 1;
        reply[1] = (unsigned char)server->socks_auth_status;
        test_send_all(client, (const char *)reply, 2);
        if (server->socks_auth_status != 0) {
            return;
        }
    }
    {
        unsigned char head[4];
        unsigned char rest[512];
        size_t rest_length;
        TestSocket origin;
        if (!test_recv_exact(client, head, 4)) {
            return;
        }
        capture_request(server, (const char *)head, 4);
        if (head[3] == 1) {
            rest_length = 4 + 2;
        } else if (head[3] == 4) {
            rest_length = 16 + 2;
        } else if (head[3] == 3) {
            if (!test_recv_exact(client, rest, 1)) {
                return;
            }
            capture_request(server, (const char *)rest, 1);
            rest_length = rest[0] + 2;
            if (!test_recv_exact(client, rest + 1, rest_length)) {
                return;
            }
            capture_request(server, (const char *)rest + 1,
                            rest_length);
            goto connect_done;
        } else {
            return;
        }
        if (!test_recv_exact(client, rest, rest_length)) {
            return;
        }
        capture_request(server, (const char *)rest, rest_length);
    connect_done:
        memset(reply, 0, sizeof reply);
        reply[0] = 5;
        reply[1] = (unsigned char)server->socks_reply_code;
        reply[3] = 1;
        reply[4] = 127;
        reply[7] = 1;
        test_send_all(client, (const char *)reply, 10);
        if (server->socks_reply_code != 0) {
            return;
        }
        origin = test_connect_origin(server->relay_port);
        if (origin == TEST_INVALID_SOCKET) {
            return;
        }
        relay_sockets(client, origin);
        test_close(origin);
    }
}

/* CONNECT relay: records the CONNECT head, answers 200, and
   relays raw bytes to the origin until either side closes,
   which is how a real proxy tunnel behaves. */
static void serve_connect_relay(TestServer *server,
                                TestSocket client) {
    char request[8192];
    size_t used = read_request(client, request, sizeof request,
                               test_io_timeout_ms(server));
    TestSocket origin;
    static const char established[] =
        "HTTP/1.1 200 Connection Established\r\n\r\n";
    capture_request(server, request, used);
    capture_request(server, "\n=====\n", 7);
    origin = test_connect_origin(server->relay_port);
    if (origin == TEST_INVALID_SOCKET) {
        return;
    }
    test_send_all(client, established, sizeof established - 1);
    relay_sockets(client, origin);
    test_close(origin);
}


typedef struct {
    TestServer *server;
    TestSocket client;
    mbedtls_ssl_context *ssl;
    int32_t stream_id;
    int responded;
    size_t body_at;
} H2TestState;

static ssize_t h2_test_send(nghttp2_session *session,
                            const uint8_t *data, size_t length,
                            int flags, void *user_data) {
    H2TestState *state = (H2TestState *)user_data;
    int ok;
    (void)session;
    (void)flags;
    ok = state->ssl != NULL
             ? test_ssl_write_all(state->ssl, (const char *)data,
                                  length)
             : test_send_all(state->client, (const char *)data,
                             length);
    return ok ? (ssize_t)length : NGHTTP2_ERR_CALLBACK_FAILURE;
}

static ssize_t h2_test_recv(nghttp2_session *session, uint8_t *data,
                            size_t length, int flags,
                            void *user_data) {
    H2TestState *state = (H2TestState *)user_data;
    int got;
    (void)session;
    (void)flags;
    if (state->ssl != NULL) {
        got = mbedtls_ssl_read(state->ssl, data, length);
        if (got == MBEDTLS_ERR_SSL_WANT_READ ||
            got == MBEDTLS_ERR_SSL_WANT_WRITE) {
            return NGHTTP2_ERR_WOULDBLOCK;
        }
    } else {
        got = (int)recv(state->client, (char *)data, (int)length, 0);
        if (got < 0) {
            int would_block;
#if defined(_WIN32)
            would_block = WSAGetLastError() == WSAEWOULDBLOCK;
#else
            would_block = errno == EAGAIN || errno == EWOULDBLOCK;
#endif
            if (would_block) {
                return NGHTTP2_ERR_WOULDBLOCK;
            }
        }
    }
    if (got < 0) {
        return NGHTTP2_ERR_CALLBACK_FAILURE;
    }
    if (got == 0) {
        return NGHTTP2_ERR_EOF;
    }
    return got;
}

static int h2_test_on_header(nghttp2_session *session,
                             const nghttp2_frame *frame,
                             const uint8_t *name, size_t name_length,
                             const uint8_t *value,
                             size_t value_length, uint8_t flags,
                             void *user_data) {
    H2TestState *state = (H2TestState *)user_data;
    (void)session;
    (void)flags;
    if (frame->hd.type == NGHTTP2_HEADERS) {
        state->stream_id = frame->hd.stream_id;
        capture_request(state->server, (const char *)name,
                        name_length);
        capture_request(state->server, ": ", 2);
        capture_request(state->server, (const char *)value,
                        value_length);
        capture_request(state->server, "\n", 1);
    }
    return 0;
}

static int h2_test_on_data(nghttp2_session *session, uint8_t flags,
                           int32_t stream_id, const uint8_t *data,
                           size_t length, void *user_data) {
    H2TestState *state = (H2TestState *)user_data;
    (void)session;
    (void)flags;
    (void)stream_id;
    capture_request(state->server, (const char *)data, length);
    return 0;
}

static ssize_t h2_test_read_body(nghttp2_session *session,
                                 int32_t stream_id, uint8_t *data,
                                 size_t length, uint32_t *flags,
                                 nghttp2_data_source *source,
                                 void *user_data) {
    static const char body[] = "hello h2";
    H2TestState *state = (H2TestState *)user_data;
    size_t remaining = (sizeof body - 1) - state->body_at;
    size_t take = remaining < length ? remaining : length;
    (void)session;
    (void)stream_id;
    (void)source;
    memcpy(data, body + state->body_at, take);
    state->body_at += take;
    if (state->body_at >= sizeof body - 1) {
        *flags |= NGHTTP2_DATA_FLAG_EOF;
    }
    return (ssize_t)take;
}

static int h2_test_on_frame(nghttp2_session *session,
                            const nghttp2_frame *frame,
                            void *user_data) {
    H2TestState *state = (H2TestState *)user_data;
    if (!state->responded &&
        (frame->hd.flags & NGHTTP2_FLAG_END_STREAM) != 0 &&
        (frame->hd.type == NGHTTP2_HEADERS ||
         frame->hd.type == NGHTTP2_DATA)) {
        static const nghttp2_nv headers[] = {
            {(uint8_t *)":status", (uint8_t *)"200", 7, 3,
             NGHTTP2_NV_FLAG_NONE},
            {(uint8_t *)"content-type", (uint8_t *)"text/plain",
             12, 10, NGHTTP2_NV_FLAG_NONE},
            {(uint8_t *)"set-cookie",
             (uint8_t *)"h2cookie=1; Path=/", 10, 18,
             NGHTTP2_NV_FLAG_NONE},
            {(uint8_t *)"content-length", (uint8_t *)"8", 14, 1,
             NGHTTP2_NV_FLAG_NONE},
        };
        nghttp2_data_provider provider;
        provider.source.ptr = state;
        provider.read_callback = h2_test_read_body;
        if (nghttp2_submit_response(session, frame->hd.stream_id,
                                    headers, 4, &provider) == 0) {
            state->responded = 1;
        }
    }
    return 0;
}

static void serve_h2_session(TestServer *server, TestSocket client,
                             mbedtls_ssl_context *ssl,
                             TlsBio *bio) {
    H2TestState state;
    nghttp2_session_callbacks *callbacks = NULL;
    nghttp2_session *session = NULL;
    int rounds = 0;
    int64_t deadline = test_now_ms() + TEST_SESSION_TIMEOUT_MS;
    memset(&state, 0, sizeof state);
    state.server = server;
    state.client = client;
    state.ssl = ssl;
    if (nghttp2_session_callbacks_new(&callbacks) != 0) {
        return;
    }
    nghttp2_session_callbacks_set_send_callback(callbacks,
                                                h2_test_send);
    nghttp2_session_callbacks_set_recv_callback(callbacks,
                                                h2_test_recv);
    nghttp2_session_callbacks_set_on_header_callback(
        callbacks, h2_test_on_header);
    nghttp2_session_callbacks_set_on_data_chunk_recv_callback(
        callbacks, h2_test_on_data);
    nghttp2_session_callbacks_set_on_frame_recv_callback(
        callbacks, h2_test_on_frame);
    if (nghttp2_session_server_new3(&session, callbacks, &state,
                                    NULL, NULL) != 0) {
        nghttp2_session_callbacks_del(callbacks);
        return;
    }
    nghttp2_session_callbacks_del(callbacks);
    test_set_blocking(client, 0);
    if (bio != NULL) {
        bio->nonblocking = 1;
    }
    nghttp2_submit_settings(session, NGHTTP2_FLAG_NONE, NULL, 0);
    while (rounds++ < 1000 && test_now_ms() < deadline &&
           (nghttp2_session_want_read(session) ||
            nghttp2_session_want_write(session))) {
        fd_set readable;
        struct timeval timeout;
        int64_t left;
        if (nghttp2_session_send(session) != 0) {
            break;
        }
        if (state.responded &&
            !nghttp2_session_want_write(session)) {
            break;
        }
        if (nghttp2_session_recv(session) != 0) {
            break;
        }
        if (state.responded) {
            continue; /* flush the response before waiting */
        }
        left = deadline - test_now_ms();
        if (left <= 0) {
            break;
        }
        FD_ZERO(&readable);
        FD_SET(client, &readable);
        timeout.tv_sec = left > 10000 ? 10 : (long)(left / 1000);
        timeout.tv_usec =
            left > 10000 ? 0 : (long)(left % 1000) * 1000;
#if defined(_WIN32)
        if (select(0, &readable, NULL, NULL, &timeout) <= 0) {
            break;
        }
#else
        if (select(client + 1, &readable, NULL, NULL, &timeout) <=
            0) {
            break;
        }
#endif
    }
    /* Graceful close: GOAWAY, flush, then drain until the
       client closes. Closing with unread client frames queued
       makes Windows send RST, which can destroy the response
       before the client reads it. */
    nghttp2_submit_goaway(session, NGHTTP2_FLAG_NONE, 0,
                          NGHTTP2_NO_ERROR, NULL, 0);
    nghttp2_session_send(session);
    for (rounds = 0; rounds < 20 && test_now_ms() < deadline;
         rounds++) {
        fd_set readable;
        struct timeval timeout;
        FD_ZERO(&readable);
        FD_SET(client, &readable);
        timeout.tv_sec = 0;
        timeout.tv_usec = 100000;
#if defined(_WIN32)
        if (select(0, &readable, NULL, NULL, &timeout) <= 0) {
            break;
        }
#else
        if (select(client + 1, &readable, NULL, NULL, &timeout) <=
            0) {
            break;
        }
#endif
        if (nghttp2_session_recv(session) != 0) {
            break;
        }
        nghttp2_session_send(session);
    }
    nghttp2_session_del(session);
}

#if defined(_WIN32)
static DWORD WINAPI server_main(LPVOID argument)
#else
static void *server_main(void *argument)
#endif
{
    TestServer *server = (TestServer *)argument;
    int i;
    for (i = 0; i < server->connections; i++) {
        TestSocket client = test_accept_timeout(
            server->listener, test_accept_timeout_ms(server),
            test_io_timeout_ms(server));
        if (client == TEST_INVALID_SOCKET) {
            server->accept_timed_out = 1;
            break;
        }
        server->accepted = i + 1;
        if (server->socks) {
            serve_socks(server, client);
        } else if (server->use_tls) {
            serve_one_tls(server, client);
        } else if (server->use_h2) {
            serve_h2_session(server, client, NULL, NULL);
        } else if (server->relay_port != 0) {
            serve_connect_relay(server, client);
        } else {
            serve_one_plain(server, client, i);
        }
        test_close(client);
    }
    test_close(server->listener);
    server->done = 1;
#if defined(_WIN32)
    return 0;
#else
    return NULL;
#endif
}

typedef struct {
    TestServer server;
#if defined(_WIN32)
    HANDLE thread;
#else
    pthread_t thread;
#endif
} RunningServer;

/* configure runs after bind but before the server thread
   starts, so every field the thread reads is written before
   thread creation (a happens-before edge on every platform).
   Writing server fields after start_server returns races the
   thread and intermittently served the wrong behavior. */
typedef void (*TestServerConfigure)(TestServer *server,
                                    void *context);

static void start_server_configured(
    RunningServer *running, int use_tls, int connections,
    const char *response, int use_h2, int require_client_cert,
    TestServerConfigure configure, void *context) {
    struct sockaddr_in address;
    socklen_t address_length = sizeof address;
#if defined(_WIN32)
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
#endif
    memset(running, 0, sizeof *running);
    running->server.use_tls = use_tls;
    running->server.use_h2 = use_h2;
    running->server.require_client_cert = require_client_cert;
    running->server.connections = connections;
    running->server.response = response;
    running->server.listener = socket(AF_INET, SOCK_STREAM, 0);
    TEST_ASSERT_TRUE(running->server.listener !=
                     TEST_INVALID_SOCKET);
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    /* 127.0.0.1; INADDR_LOOPBACK is not exposed by every
       platform header set. */
    address.sin_addr.s_addr = htonl(0x7f000001u);
    address.sin_port = 0;
    TEST_ASSERT_EQUAL_INT(
        0, bind(running->server.listener,
                (struct sockaddr *)&address, sizeof address));
    TEST_ASSERT_EQUAL_INT(0, listen(running->server.listener, 8));
    TEST_ASSERT_EQUAL_INT(
        0, getsockname(running->server.listener,
                       (struct sockaddr *)&address,
                       &address_length));
    running->server.port = (int)ntohs(address.sin_port);
    if (configure != NULL) {
        configure(&running->server, context);
    }
#if defined(_WIN32)
    running->thread =
        CreateThread(NULL, 0, server_main, &running->server, 0, NULL);
    TEST_ASSERT_NOT_NULL(running->thread);
#else
    TEST_ASSERT_EQUAL_INT(
        0, pthread_create(&running->thread, NULL, server_main,
                          &running->server));
#endif
}

static void start_server_ex(RunningServer *running, int use_tls,
                            int connections,
                            const char *response, int use_h2,
                            int require_client_cert) {
    start_server_configured(running, use_tls, connections,
                            response, use_h2,
                            require_client_cert, NULL, NULL);
}

static void start_server(RunningServer *running, int use_tls,
                         int connections, const char *response) {
    start_server_ex(running, use_tls, connections, response, 0, 0);
}

struct ScriptedConfig {
    const char *const *responses;
    int relay_port;
    int socks;
    int socks_method_reply;
    int socks_auth_status;
    int socks_reply_code;
    int response_delay_ms;
    int trickle;
    const char *binary_response;
    size_t binary_response_length;
};

static void configure_scripted(TestServer *server, void *context) {
    struct ScriptedConfig *config =
        (struct ScriptedConfig *)context;
    server->responses = config->responses;
    server->relay_port = config->relay_port;
    server->socks = config->socks;
    server->socks_method_reply = config->socks_method_reply;
    server->socks_auth_status = config->socks_auth_status;
    server->socks_reply_code = config->socks_reply_code;
    server->response_delay_ms = config->response_delay_ms;
    server->trickle = config->trickle;
    server->binary_response = config->binary_response;
    server->binary_response_length =
        config->binary_response_length;
}

static void start_scripted(RunningServer *running, int connections,
                           const char *const *responses) {
    struct ScriptedConfig config;
    memset(&config, 0, sizeof config);
    config.responses = responses;
    start_server_configured(running, 0, connections, "", 0, 0,
                            configure_scripted, &config);
}

static void start_relay(RunningServer *running, int relay_port) {
    struct ScriptedConfig config;
    memset(&config, 0, sizeof config);
    config.relay_port = relay_port;
    start_server_configured(running, 0, 1, "", 0, 0,
                            configure_scripted, &config);
}

static void start_socks(RunningServer *running, int relay_port,
                        int method_reply, int auth_status,
                        int reply_code) {
    struct ScriptedConfig config;
    memset(&config, 0, sizeof config);
    config.socks = 1;
    config.relay_port = relay_port;
    config.socks_method_reply = method_reply;
    config.socks_auth_status = auth_status;
    config.socks_reply_code = reply_code;
    start_server_configured(running, 0, 1, "", 0, 0,
                            configure_scripted, &config);
}

static void start_tls_proxy(RunningServer *running,
                            int relay_port) {
    struct ScriptedConfig config;
    memset(&config, 0, sizeof config);
    config.relay_port = relay_port;
    start_server_configured(running, 1, 1, "", 0, 0,
                            configure_scripted, &config);
}

/* Plain origin on [::1]. Returns 0 when IPv6 loopback is
   unavailable so the caller can ignore the test. */
static int start_ipv6_origin(RunningServer *running,
                             const char *response) {
    struct sockaddr_in6 address;
    socklen_t address_length = sizeof address;
#if defined(_WIN32)
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
#endif
    memset(running, 0, sizeof *running);
    running->server.connections = 1;
    running->server.response = response;
    running->server.listener = socket(AF_INET6, SOCK_STREAM, 0);
    if (running->server.listener == TEST_INVALID_SOCKET) {
        return 0;
    }
    memset(&address, 0, sizeof address);
    address.sin6_family = AF_INET6;
    address.sin6_addr.s6_addr[15] = 1;
    address.sin6_port = 0;
    if (bind(running->server.listener,
             (struct sockaddr *)&address, sizeof address) != 0 ||
        listen(running->server.listener, 8) != 0 ||
        getsockname(running->server.listener,
                    (struct sockaddr *)&address,
                    &address_length) != 0) {
        test_close(running->server.listener);
        return 0;
    }
    running->server.port = (int)ntohs(address.sin6_port);
#if defined(_WIN32)
    running->thread =
        CreateThread(NULL, 0, server_main, &running->server, 0,
                     NULL);
    return running->thread != NULL;
#else
    return pthread_create(&running->thread, NULL, server_main,
                          &running->server) == 0;
#endif
}

/* The running test, for hang diagnostics. Written by the
   main thread before each test and read by the watchdog
   and the bounded join; the name is a string literal. */
static const char *volatile test_current_name = "(startup)";
static volatile int64_t test_current_started_ms = 0;

/* Waits up to timeout_ms for the server thread to finish,
   then joins it. Returns 1 when the thread finished. The
   server waits are each bounded, so this is a backstop:
   a thread still running at the bound is a fixture bug,
   and the caller fails the process with the counts rather
   than hanging until the Bazel timeout kills it unnamed. */
static int wait_server(RunningServer *running, int timeout_ms) {
    int64_t deadline = test_now_ms() + timeout_ms;
    while (!running->server.done) {
        if (test_now_ms() >= deadline) {
            return 0;
        }
        test_sleep_ms(5);
    }
#if defined(_WIN32)
    WaitForSingleObject(running->thread, INFINITE);
    CloseHandle(running->thread);
#else
    pthread_join(running->thread, NULL);
#endif
    return 1;
}

static void join_server(RunningServer *running) {
    if (!wait_server(running, TEST_JOIN_TIMEOUT_MS)) {
        fprintf(stderr,
                "test_https: server thread did not finish "
                "within %d ms in %s (port %d, accepted %d of "
                "%d connections)\n",
                TEST_JOIN_TIMEOUT_MS, test_current_name,
                running->server.port, running->server.accepted,
                running->server.connections);
        fflush(stderr);
        _Exit(1);
    }
    if (running->server.accept_timed_out) {
        /* A missing connection is a hard fixture failure:
           continuing would leave any sibling server thread
           writing into reused stack. Fail the process with
           the counts, in the named test, at the bound. */
        fprintf(stderr,
                "test_https: server on port %d accepted %d "
                "of %d connections within %d ms in %s; the "
                "client never connected\n",
                running->server.port, running->server.accepted,
                running->server.connections,
                test_accept_timeout_ms(&running->server),
                test_current_name);
        fflush(stderr);
        _Exit(1);
    }
}

/* Watchdog for a client stuck inside run_source, where no
   server wait bounds it (an async future that never
   completes, a deadlock in the transport). Fails the
   process naming the test instead of letting the Bazel
   timeout kill the suite with no output. */
#if defined(_WIN32)
static DWORD WINAPI test_watchdog_main(LPVOID argument)
#else
static void *test_watchdog_main(void *argument)
#endif
{
    static volatile int running = 1;
    (void)argument;
    while (running) {
        int64_t started = test_current_started_ms;
        test_sleep_ms(250);
        if (started != 0 &&
            test_now_ms() - started > TEST_WATCHDOG_TIMEOUT_MS) {
            fprintf(stderr,
                    "test_https: %s did not finish within "
                    "%d ms; aborting the suite\n",
                    test_current_name,
                    TEST_WATCHDOG_TIMEOUT_MS);
            fflush(stderr);
            _Exit(124);
        }
    }
#if defined(_WIN32)
    return 0;
#else
    return NULL;
#endif
}

static void start_watchdog(void) {
#if defined(_WIN32)
    HANDLE thread = CreateThread(NULL, 0, test_watchdog_main,
                                 NULL, 0, NULL);
    if (thread != NULL) {
        CloseHandle(thread);
    }
#else
    pthread_t thread;
    if (pthread_create(&thread, NULL, test_watchdog_main,
                       NULL) == 0) {
        pthread_detach(thread);
    }
#endif
}

/* Escapes PEM text into a Freya string literal body. */
/* A Freya string literal for value, or EMPTY STRING when
   value is empty: the quoted empty literal is an error. */
static const char *string_literal(char *buffer, size_t size,
                                  const char *value) {
    if (value[0]) {
        snprintf(buffer, size, "\"%s\"", value);
    } else {
        snprintf(buffer, size, "EMPTY STRING");
    }
    return buffer;
}

static char *escaped(const char *pem) {
    size_t length = strlen(pem);
    char *out = (char *)malloc(length * 2 + 1);
    size_t i;
    size_t at = 0;
    for (i = 0; i < length; i++) {
        if (pem[i] == '\n') {
            out[at++] = '\\';
            out[at++] = 'n';
        } else {
            out[at++] = pem[i];
        }
    }
    out[at] = '\0';
    return out;
}

static const char *CHUNKED_RESPONSE =
    "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n"
    "Connection: close\r\n\r\n"
    "5\r\nhello\r\n6\r\n https\r\n0\r\n\r\n";

static void test_https_get_ca_verified(void) {
    RunningServer running;
    char *ca = escaped(TEST_CA_PEM);
    char source[8192];
    RunResult result;
    start_server(&running, 1, 1, CHUNKED_RESPONSE);
    snprintf(source, sizeof source,
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tIMMUTABLE VALUE VARIABLE ca: string = \"%s\"\n"
             "\tprint(https::get_ca(\"https://localhost:%d/hello?x=1\", ca).value_or(\"ERR\"))\n"
             "END FUNCTION main\n",
             ca, running.server.port);
    result = run_source(source);
    join_server(&running);
    free(ca);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("hello https\n", result.output);
}

static void test_https_wrong_ca_rejected(void) {
    RunningServer running;
    char *ca = escaped(TEST_OTHER_CA_PEM);
    char source[8192];
    RunResult result;
    start_server(&running, 1, 1, CHUNKED_RESPONSE);
    snprintf(source, sizeof source,
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tIMMUTABLE VALUE VARIABLE ca: string = \"%s\"\n"
             "\tMATCH https::get_ca(\"https://localhost:%d/\", ca):\n"
             "\t\tCASE Success(IMMUTABLE VALUE body):\n"
             "\t\t\tprint(\"unexpected ok\")\n"
             "\t\tEND\n"
             "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
             "\t\t\tprint(message.contains(\"verification\"))\n"
             "\t\tEND\n"
             "\tEND\n"
             "END FUNCTION main\n",
             ca, running.server.port);
    result = run_source(source);
    join_server(&running);
    free(ca);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("true\n", result.output);
}

static void test_https_system_roots_reject_test_ca(void) {
    /* The test CA is in no system store, so verified https_get
       and http_get on an https URL must both fail. */
    RunningServer running;
    char source[4096];
    RunResult result;
    start_server(&running, 1, 2, CHUNKED_RESPONSE);
    snprintf(source, sizeof source,
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tprint(https::get(\"https://localhost:%d/\").is_failure())\n"
             "\tprint(https::get_any_scheme(\"https://localhost:%d/\").is_failure())\n"
             "END FUNCTION main\n",
             running.server.port, running.server.port);
    result = run_source(source);
    join_server(&running);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("true\ntrue\n", result.output);
}

static void test_async_https_get_ca(void) {
    RunningServer running;
    char *ca = escaped(TEST_CA_PEM);
    char source[8192];
    RunResult result;
    start_server(&running, 1, 1, CHUNKED_RESPONSE);
    snprintf(source, sizeof source,
             "FROM std::asynchronous IMPORT block_on_task\n"
             "FROM std IMPORT https\n"
             "PRIVATE ASYNCHRONOUS FUNCTION fetch(IMMUTABLE VALUE ca: string) RETURNS IMMUTABLE VALUE Future OF string:\n"
             "\tIMMUTABLE VALUE VARIABLE result: Result OF string AND string = AWAIT https::get_ca_asynchronous(\"https://127.0.0.1:%d/asynchronous\", ca)\n"
             "\tRETURN result.value_or(\"ERR\")\n"
             "END FUNCTION fetch\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tprint(block_on_task(fetch(\"%s\")))\n"
             "END FUNCTION main\n",
             running.server.port, ca);
    result = run_source(source);
    join_server(&running);
    free(ca);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("hello https\n", result.output);
}

static void test_http_chunked_and_content_length(void) {
    RunningServer running;
    char source[4096];
    RunResult result;
    start_server(&running, 0, 2, CHUNKED_RESPONSE);
    snprintf(source, sizeof source,
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tprint(https::get_any_scheme(\"http://127.0.0.1:%d/a\").value_or(\"ERR\"))\n"
             "\tprint(https::get_any_scheme(\"http://127.0.0.1:%d/b\").value_or(\"ERR\"))\n"
             "END FUNCTION main\n",
             running.server.port, running.server.port);
    result = run_source(source);
    join_server(&running);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("hello https\nhello https\n",
                             result.output);
}

static void test_url_rejections(void) {
    RunResult result = run_source(
        "FROM std IMPORT https\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(https::get(\"http://localhost/\").is_failure())\n"
        "\tprint(https::get_any_scheme(\"ftp://localhost/\").is_failure())\n"
        "\tprint(https::get_any_scheme(\"http://user@localhost/\").is_failure())\n"
        "\tprint(https::get_any_scheme(\"http://localhost:99999/\").is_failure())\n"
        "\tprint(https::get_any_scheme(\"http://local host/\").is_failure())\n"
        "\tprint(https::get_ca(\"https://localhost/\", \"not a pem\").is_failure())\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("true\ntrue\ntrue\ntrue\ntrue\ntrue\n",
                             result.output);
}

/* ---------------------------------------------------------------- */
/* Redirect and proxy policy                                        */

static const char *OK_FINAL =
    "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n"
    "Connection: close\r\n\r\nfinal";

/* Runs one http_request against a two-hop scripted server:
   hop one answers redirect_response, hop two answers
   OK_FINAL. Returns the run result; captured holds both
   requests. */
static RunResult run_redirect(const char *method, const char *path,
                              const char *headers_freya,
                              const char *body,
                              const char *redirect_response,
                              int max_redirects, char *captured,
                              size_t captured_size) {
    RunningServer running;
    const char *responses[2];
    char source[4096];
    RunResult result;
    responses[0] = redirect_response;
    responses[1] = OK_FINAL;
    start_scripted(&running, 2, responses);
    snprintf(source, sizeof source,
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tMATCH https::request(\"%s\", \"http://127.0.0.1:%d%s\", %s, \"%s\", %d, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END):\n"
             "\t\tCASE Success(IMMUTABLE VALUE body):\n"
             "\t\t\tprint(body)\n"
             "\t\tEND\n"
             "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
             "\t\t\tprint(\"ERR:\" + message)\n"
             "\t\tEND\n"
             "\tEND\n"
             "END FUNCTION main\n",
             method, running.server.port, path, headers_freya, body,
             max_redirects);
    result = run_source(source);
    join_server(&running);
    snprintf(captured, captured_size, "%s", running.server.captured);
    return result;
}

static void test_redirect_chain_relative_and_absolute(void) {
    RunningServer running;
    char source[4096];
    char location[256];
    char second[256];
    const char *responses[3] = {NULL, NULL, NULL};
    RunResult result;
    /* Hop 1: relative ../ resolution. Hop 2: absolute URL.
       Hop 3: final. Location is the last header on hop 1,
       which also pins the last-header truncation fix. */
    start_scripted(&running, 3, responses);
    snprintf(location, sizeof location,
             "HTTP/1.1 302 Found\r\nContent-Length: 0\r\n"
             "Location: ../next?x=1\r\n\r\n");
    snprintf(second, sizeof second,
             "HTTP/1.1 307 Temporary Redirect\r\n"
             "Location: http://127.0.0.1:%d/final\r\n"
             "Content-Length: 0\r\n\r\n",
             running.server.port);
    responses[0] = location;
    responses[1] = second;
    responses[2] = OK_FINAL;
    snprintf(source, sizeof source,
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tprint(https::request(\"GET\", \"http://127.0.0.1:%d/a/b/start\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
             "END FUNCTION main\n",
             running.server.port);
    result = run_source(source);
    join_server(&running);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("final\n", result.output);
    TEST_ASSERT_NOT_NULL(strstr(running.server.captured,
                                "GET /a/next?x=1 "));
    TEST_ASSERT_NOT_NULL(strstr(running.server.captured,
                                "GET /final "));
}

static void test_redirect_method_rewrite_matrix(void) {
    static const int statuses[] = {301, 302, 303, 307, 308};
    size_t i;
    for (i = 0; i < sizeof statuses / sizeof statuses[0]; i++) {
        char redirect_response[256];
        char captured[16384];
        RunResult result;
        const char *second;
        int preserves = statuses[i] == 307 || statuses[i] == 308;
        snprintf(redirect_response, sizeof redirect_response,
                 "HTTP/1.1 %d Redirect\r\nLocation: /final\r\n"
                 "Content-Length: 0\r\nConnection: close\r\n\r\n",
                 statuses[i]);
        result = run_redirect(
            "POST", "/submit",
            "ARRAY \"Content-Type: text/plain\", \"X-Test: yes\" END",
            "payload", redirect_response, 10, captured,
            sizeof captured);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_EQUAL_STRING("final\n", result.output);
        second = strstr(captured, "=====");
        TEST_ASSERT_NOT_NULL(second);
        if (preserves) {
            TEST_ASSERT_NOT_NULL(strstr(second, "POST /final "));
            TEST_ASSERT_NOT_NULL(strstr(second, "payload"));
            TEST_ASSERT_NOT_NULL(
                strstr(second, "Content-Type: text/plain"));
            TEST_ASSERT_NOT_NULL(
                strstr(second, "Content-Length: 7"));
        } else {
            TEST_ASSERT_NOT_NULL(strstr(second, "GET /final "));
            TEST_ASSERT_NULL(strstr(second, "payload"));
            /* libcurl drops the body and its length on a
               rewrite; caller headers, Content-Type
               included, are kept. */
            TEST_ASSERT_NOT_NULL(
                strstr(second, "Content-Type: text/plain"));
            TEST_ASSERT_NULL(strstr(second, "Content-Length"));
        }
        TEST_ASSERT_NOT_NULL(strstr(second, "X-Test: yes"));
    }
    /* 303 rewrites PUT to GET; 301 preserves PUT. */
    {
        char captured[16384];
        RunResult result = run_redirect(
            "PUT", "/submit", "ARRAY END", "data",
            "HTTP/1.1 303 See Other\r\nLocation: /final\r\n"
            "Content-Length: 0\r\nConnection: close\r\n\r\n",
            10, captured, sizeof captured);
        const char *second;
        TEST_ASSERT_EQUAL_STRING("final\n", result.output);
        second = strstr(captured, "=====");
        TEST_ASSERT_NOT_NULL(second);
        TEST_ASSERT_NOT_NULL(strstr(second, "GET /final "));
        TEST_ASSERT_NULL(strstr(second, "data"));
    }
    {
        char captured[16384];
        RunResult result = run_redirect(
            "PUT", "/submit", "ARRAY END", "data",
            "HTTP/1.1 301 Moved\r\nLocation: /final\r\n"
            "Content-Length: 0\r\nConnection: close\r\n\r\n",
            10, captured, sizeof captured);
        const char *second;
        TEST_ASSERT_EQUAL_STRING("final\n", result.output);
        second = strstr(captured, "=====");
        TEST_ASSERT_NOT_NULL(second);
        TEST_ASSERT_NOT_NULL(strstr(second, "PUT /final "));
        TEST_ASSERT_NOT_NULL(strstr(second, "data"));
    }
}

static void test_redirect_cross_host_strips_credentials(void) {
    RunningServer running;
    const char *responses[2];
    char redirect_response[256];
    char source[4096];
    RunResult result;
    const char *second;
    responses[0] = redirect_response;
    responses[1] = OK_FINAL;
    start_scripted(&running, 2, responses);
    /* 127.0.0.1 to localhost is a different origin on the
       same server, so both requests are captured here. */
    snprintf(redirect_response, sizeof redirect_response,
             "HTTP/1.1 302 Found\r\n"
             "Location: http://localhost:%d/final\r\n"
             "Content-Length: 0\r\nConnection: close\r\n\r\n",
             running.server.port);
    snprintf(source, sizeof source,
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tprint(https::request(\"GET\", \"http://127.0.0.1:%d/start\", ARRAY \"Authorization: Bearer secret\", \"Cookie: session=abc\", \"X-Test: yes\" END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
             "END FUNCTION main\n",
             running.server.port);
    result = run_source(source);
    join_server(&running);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("final\n", result.output);
    TEST_ASSERT_NOT_NULL(
        strstr(running.server.captured, "Authorization: Bearer"));
    second = strstr(running.server.captured, "=====");
    TEST_ASSERT_NOT_NULL(second);
    TEST_ASSERT_NULL(strstr(second, "Authorization"));
    TEST_ASSERT_NULL(strstr(second, "Cookie"));
    TEST_ASSERT_NOT_NULL(strstr(second, "X-Test: yes"));
}

static void test_redirect_loop_too_many_and_zero(void) {
    /* Loop: /loop redirects to itself. libcurl follows
       until the budget is spent, then errors; there is no
       separate loop detection. */
    {
        RunningServer running;
        const char *responses[3];
        char source[4096];
        RunResult result;
        responses[0] =
            "HTTP/1.1 302 Found\r\nLocation: /loop\r\n"
            "Content-Length: 0\r\nConnection: close\r\n\r\n";
        responses[1] = responses[0];
        responses[2] = responses[0];
        start_scripted(&running, 3, responses);
        snprintf(source, sizeof source,
                 "FROM std IMPORT https\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tMATCH https::request(\"GET\", \"http://127.0.0.1:%d/loop\", ARRAY END, EMPTY STRING, 2, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END):\n"
                 "\t\tCASE Success(IMMUTABLE VALUE body):\n"
                 "\t\t\tprint(\"unexpected ok\")\n"
                 "\t\tEND\n"
                 "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
                 "\t\t\tprint(message.contains(\"too many redirects\"))\n"
                 "\t\tEND\n"
                 "\tEND\n"
                 "END FUNCTION main\n",
                 running.server.port);
        result = run_source(source);
        join_server(&running);
        TEST_ASSERT_EQUAL_STRING("true\n", result.output);
    }
    /* Too many: a two-hop chain with a budget of one. */
    {
        RunningServer running;
        const char *responses[2];
        char source[4096];
        RunResult result;
        responses[0] =
            "HTTP/1.1 302 Found\r\nLocation: /b\r\n"
            "Content-Length: 0\r\nConnection: close\r\n\r\n";
        responses[1] =
            "HTTP/1.1 302 Found\r\nLocation: /c\r\n"
            "Content-Length: 0\r\nConnection: close\r\n\r\n";
        start_scripted(&running, 2, responses);
        snprintf(source, sizeof source,
                 "FROM std IMPORT https\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tMATCH https::request(\"GET\", \"http://127.0.0.1:%d/a\", ARRAY END, EMPTY STRING, 1, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END):\n"
                 "\t\tCASE Success(IMMUTABLE VALUE body):\n"
                 "\t\t\tprint(\"unexpected ok\")\n"
                 "\t\tEND\n"
                 "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
                 "\t\t\tprint(message.contains(\"too many redirects\"))\n"
                 "\t\tEND\n"
                 "\tEND\n"
                 "END FUNCTION main\n",
                 running.server.port);
        result = run_source(source);
        join_server(&running);
        TEST_ASSERT_EQUAL_STRING("true\n", result.output);
    }
    /* Zero budget: do not follow, return the 3xx body. */
    {
        RunningServer running;
        const char *responses[1];
        char source[4096];
        RunResult result;
        responses[0] =
            "HTTP/1.1 302 Found\r\nLocation: /final\r\n"
            "Content-Length: 4\r\n\r\nbody";
        start_scripted(&running, 1, responses);
        snprintf(source, sizeof source,
                 "FROM std IMPORT https\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tprint(https::request(\"GET\", \"http://127.0.0.1:%d/a\", ARRAY END, EMPTY STRING, 0, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
                 "END FUNCTION main\n",
                 running.server.port);
        result = run_source(source);
        join_server(&running);
        TEST_ASSERT_EQUAL_STRING("body\n", result.output);
    }
    /* Non-http(s) redirect target is rejected after one hop,
       so the server expects exactly one connection. */
    {
        RunningServer running;
        const char *responses[1];
        char source[4096];
        RunResult result;
        responses[0] =
            "HTTP/1.1 302 Found\r\n"
            "Location: ftp://example.com/file\r\n"
            "Content-Length: 0\r\n\r\n";
        start_scripted(&running, 1, responses);
        snprintf(source, sizeof source,
                 "FROM std IMPORT https\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tMATCH https::request(\"GET\", \"http://127.0.0.1:%d/a\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END):\n"
                 "\t\tCASE Success(IMMUTABLE VALUE body):\n"
                 "\t\t\tprint(\"unexpected ok\")\n"
                 "\t\tEND\n"
                 "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
                 "\t\t\tprint(message.contains(\"non-http(s)\"))\n"
                 "\t\tEND\n"
                 "\tEND\n"
                 "END FUNCTION main\n",
                 running.server.port);
        result = run_source(source);
        join_server(&running);
        TEST_ASSERT_EQUAL_STRING("true\n", result.output);
    }
}

static void test_redirect_downgrade_policy(void) {
    /* Default: https to http is Failure. Opt-in: followed. */
    int allow;
    for (allow = 0; allow <= 1; allow++) {
        RunningServer plain;
        RunningServer tls;
        const char *plain_responses[1];
        char tls_response[512];
        char *ca = escaped(TEST_CA_PEM);
        char source[8192];
        RunResult result;
        plain_responses[0] = OK_FINAL;
        if (allow) {
            start_scripted(&plain, 1, plain_responses);
        } else {
            /* No plain server: the downgrade must be rejected
               before any connection, so the target port is
               never contacted. Port 1 fails closed if the
               policy regresses. */
            memset(&plain, 0, sizeof plain);
            plain.server.port = 1;
        }
        snprintf(tls_response, sizeof tls_response,
                 "HTTP/1.1 302 Found\r\n"
                 "Location: http://127.0.0.1:%d/final\r\n"
                 "Content-Length: 0\r\n\r\n",
                 plain.server.port);
        start_server(&tls, 1, 1, tls_response);
        snprintf(source, sizeof source,
                 "FROM std IMPORT https\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tIMMUTABLE VALUE VARIABLE ca: string = \"%s\"\n"
                 "\tMATCH https::request(\"GET\", \"https://localhost:%d/start\", ARRAY END, EMPTY STRING, 10, %s, ca, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END):\n"
                 "\t\tCASE Success(IMMUTABLE VALUE body):\n"
                 "\t\t\tprint(body)\n"
                 "\t\tEND\n"
                 "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
                 "\t\t\tprint(message.contains(\"downgrade\"))\n"
                 "\t\tEND\n"
                 "\tEND\n"
                 "END FUNCTION main\n",
                 ca, tls.server.port, allow ? "TRUE" : "FALSE");
        result = run_source(source);
        join_server(&tls);
        if (allow) {
            join_server(&plain);
        }
        free(ca);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_EQUAL_STRING(allow ? "final\n" : "true\n",
                                 result.output);
    }
}

static void test_proxy_plain_and_auth(void) {
    RunningServer proxy;
    const char *responses[2];
    char source[4096];
    RunResult result;
    /* Proxy authentication is libcurl's challenge response:
       no credential is sent preemptively, the 407 Basic
       challenge is answered on the next request. */
    responses[0] =
        "HTTP/1.1 407 Proxy Authentication Required\r\n"
        "Proxy-Authenticate: Basic\r\n"
        "Content-Length: 0\r\n"
        "Proxy-Connection: close\r\n\r\n";
    responses[1] =
        "HTTP/1.1 200 OK\r\nContent-Length: 9\r\n"
        "Connection: close\r\n\r\nvia proxy";
    start_scripted(&proxy, 2, responses);
    /* The origin host is never resolved: the proxy answers. */
    snprintf(source, sizeof source,
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tprint(https::request(\"GET\", \"http://example.invalid:8080/path?q=1\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, \"http://127.0.0.1:%d\", \"alice\", \"secret\", FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
             "END FUNCTION main\n",
             proxy.server.port);
    result = run_source(source);
    join_server(&proxy);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("via proxy\n", result.output);
    /* Absolute-form target, origin Host, Basic auth answering
       the challenge: base64("alice:secret"). */
    TEST_ASSERT_NOT_NULL(strstr(
        proxy.server.captured,
        "GET http://example.invalid:8080/path?q=1 HTTP/1.1"));
    TEST_ASSERT_NOT_NULL(
        strstr(proxy.server.captured, "Host: example.invalid:8080"));
    TEST_ASSERT_NOT_NULL(strstr(
        proxy.server.captured,
        "Proxy-Authorization: Basic YWxpY2U6c2VjcmV0"));
}

static void test_proxy_auth_failure_407(void) {
    /* Plain proxy 407. */
    {
        RunningServer proxy;
        const char *responses[1];
        char source[4096];
        RunResult result;
        responses[0] =
            "HTTP/1.1 407 Proxy Authentication Required\r\n"
            "Proxy-Authenticate: Basic\r\n"
            "Content-Length: 0\r\n\r\n";
        start_scripted(&proxy, 1, responses);
        snprintf(source, sizeof source,
                 "FROM std IMPORT https\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tMATCH https::request(\"GET\", \"http://example.invalid/\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, \"http://127.0.0.1:%d\", \"alice\", \"wrong\", FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END):\n"
                 "\t\tCASE Success(IMMUTABLE VALUE body):\n"
                 "\t\t\tprint(\"unexpected ok\")\n"
                 "\t\tEND\n"
                 "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
                 "\t\t\tprint(message.contains(\"407\"))\n"
                 "\t\tEND\n"
                 "\tEND\n"
                 "END FUNCTION main\n",
                 proxy.server.port);
        result = run_source(source);
        join_server(&proxy);
        TEST_ASSERT_EQUAL_STRING("true\n", result.output);
    }
    /* CONNECT 407. */
    {
        RunningServer proxy;
        const char *responses[1];
        char source[4096];
        RunResult result;
        responses[0] =
            "HTTP/1.1 407 Proxy Authentication Required\r\n"
            "Proxy-Authenticate: Basic\r\n"
            "Content-Length: 0\r\n\r\n";
        start_scripted(&proxy, 1, responses);
        snprintf(source, sizeof source,
                 "FROM std IMPORT https\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tMATCH https::request(\"GET\", \"https://example.invalid/\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, \"http://127.0.0.1:%d\", EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END):\n"
                 "\t\tCASE Success(IMMUTABLE VALUE body):\n"
                 "\t\t\tprint(\"unexpected ok\")\n"
                 "\t\tEND\n"
                 "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
                 "\t\t\tprint(message.contains(\"407\"))\n"
                 "\t\tEND\n"
                 "\tEND\n"
                 "END FUNCTION main\n",
                 proxy.server.port);
        result = run_source(source);
        join_server(&proxy);
        TEST_ASSERT_EQUAL_STRING("true\n", result.output);
        TEST_ASSERT_NOT_NULL(strstr(proxy.server.captured,
                                    "CONNECT example.invalid:443"));
    }
}

static void test_proxy_connect_tls_tunnel(void) {
    RunningServer origin;
    RunningServer proxy;
    char *ca = escaped(TEST_CA_PEM);
    char source[8192];
    RunResult result;
    start_server(&origin, 1, 1, CHUNKED_RESPONSE);
    start_relay(&proxy, origin.server.port);
    snprintf(source, sizeof source,
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tIMMUTABLE VALUE VARIABLE ca: string = \"%s\"\n"
             "\tprint(https::request(\"GET\", \"https://localhost:%d/hello\", ARRAY END, EMPTY STRING, 10, FALSE, ca, \"http://127.0.0.1:%d\", \"alice\", \"secret\", FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
             "END FUNCTION main\n",
             ca, origin.server.port, proxy.server.port);
    result = run_source(source);
    join_server(&proxy);
    join_server(&origin);
    free(ca);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("hello https\n", result.output);
    /* No credential is sent preemptively: this relay never
       challenges, so CONNECT carries none, and the tunneled
       origin request must not either. Challenge response on
       CONNECT is covered by the Digest and NTLM tests. */
    TEST_ASSERT_NOT_NULL(strstr(proxy.server.captured, "CONNECT "));
    TEST_ASSERT_NULL(
        strstr(proxy.server.captured, "Proxy-Authorization"));
    TEST_ASSERT_NOT_NULL(
        strstr(origin.server.captured, "GET /hello "));
    TEST_ASSERT_NULL(
        strstr(origin.server.captured, "Proxy-Authorization"));
}

static void test_proxy_env_opt_in_and_no_proxy(void) {
    /* Each case: origin answers "direct", proxy answers
       "via proxy". The Freya program sets the environment
       itself and clears it before exiting, so no state leaks
       into other tests. Both cases of each variable are set:
       a CI or developer environment may carry either. */
    static const struct {
        const char *no_proxy;
        int use_env;
        const char *expected;
    } cases[] = {
        {"", 0, "direct\n"},          /* env ignored without opt-in */
        {"", 1, "via proxy\n"},       /* opt-in uses HTTP_PROXY */
        {"127.0.0.1", 1, "direct\n"}, /* exact NO_PROXY */
        {".0.0.1", 1, "via proxy\n"}, /* IP suffix is not a domain suffix in libcurl NO_PROXY matching */
        {"127.0.0.0/8", 1, "direct\n"}, /* CIDR NO_PROXY */
        {"*", 1, "direct\n"},         /* wildcard NO_PROXY */
        {"example.com", 1, "via proxy\n"}, /* no match */
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        RunningServer origin;
        RunningServer proxy;
        const char *origin_responses[1];
        const char *proxy_responses[1];
        char source[4096];
        RunResult result;
        int via_proxy = strcmp(cases[i].expected, "via proxy\n") == 0;
        origin_responses[0] =
            "HTTP/1.1 200 OK\r\nContent-Length: 6\r\n"
            "Connection: close\r\n\r\ndirect";
        proxy_responses[0] =
            "HTTP/1.1 200 OK\r\nContent-Length: 9\r\n"
            "Connection: close\r\n\r\nvia proxy";
        start_scripted(&origin, via_proxy ? 0 : 1, origin_responses);
        start_scripted(&proxy, via_proxy ? 1 : 0, proxy_responses);
        {
            char no_proxy_literal[64];
            if (cases[i].no_proxy[0]) {
                snprintf(no_proxy_literal,
                         sizeof no_proxy_literal, "\"%s\"",
                         cases[i].no_proxy);
            } else {
                snprintf(no_proxy_literal,
                         sizeof no_proxy_literal, "EMPTY STRING");
            }
            snprintf(source, sizeof source,
                 "FROM std IMPORT env\n"
                 "FROM std IMPORT https\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tenv::set(\"HTTP_PROXY\", \"http://127.0.0.1:%d\")\n"
                 "\tenv::set(\"http_proxy\", \"http://127.0.0.1:%d\")\n"
                 "\tenv::set(\"NO_PROXY\", %s)\n"
                 "\tenv::set(\"no_proxy\", %s)\n"
                 "\tprint(https::request(\"GET\", \"http://127.0.0.1:%d/\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, %s, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
                 "\tenv::set(\"HTTP_PROXY\", EMPTY STRING)\n"
                 "\tenv::set(\"http_proxy\", EMPTY STRING)\n"
                 "\tenv::set(\"NO_PROXY\", EMPTY STRING)\n"
                 "\tenv::set(\"no_proxy\", EMPTY STRING)\n"
                 "END FUNCTION main\n",
                 proxy.server.port, proxy.server.port,
                 no_proxy_literal, no_proxy_literal,
                 origin.server.port,
                 cases[i].use_env ? "TRUE" : "FALSE");
        }
        result = run_source(source);
        if (via_proxy) {
            join_server(&proxy);
            /* Origin listener saw no connection; close it by
               hand instead of joining a thread that waits for
               zero connections and already exited. */
            join_server(&origin);
        } else {
            join_server(&origin);
            join_server(&proxy);
        }
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_EQUAL_STRING(cases[i].expected, result.output);
    }
}

static void test_async_http_request_redirect(void) {
    RunningServer running;
    const char *responses[2];
    char source[4096];
    RunResult result;
    responses[0] =
        "HTTP/1.1 302 Found\r\nLocation: /final\r\n"
        "Content-Length: 0\r\nConnection: close\r\n\r\n";
    responses[1] = OK_FINAL;
    start_scripted(&running, 2, responses);
    snprintf(source, sizeof source,
             "FROM std::asynchronous IMPORT block_on_task\n"
             "FROM std IMPORT https\n"
             "PRIVATE ASYNCHRONOUS FUNCTION fetch() RETURNS IMMUTABLE VALUE Future OF string:\n"
             "\tIMMUTABLE VALUE VARIABLE result: Result OF string AND string = AWAIT https::request_asynchronous(\"GET\", \"http://127.0.0.1:%d/start\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END)\n"
             "\tRETURN result.value_or(\"ERR\")\n"
             "END FUNCTION fetch\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tprint(block_on_task(fetch()))\n"
             "\tprint(https::get(\"http://example.com/\").is_failure())\n"
             "END FUNCTION main\n",
             running.server.port);
    result = run_source(source);
    join_server(&running);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("final\ntrue\n", result.output);
}

static void test_http_request_validation(void) {
    RunResult result = run_source(
        "FROM std IMPORT https\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(https::request(\"BAD METHOD\", \"http://127.0.0.1/\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).is_failure())\n"
        "\tprint(https::request(\"GET\", \"http://127.0.0.1/\", ARRAY \"Host: evil\" END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).is_failure())\n"
        "\tprint(https::request(\"GET\", \"http://127.0.0.1/\", ARRAY \"Proxy-Authorization: Basic x\" END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).is_failure())\n"
        "\tprint(https::request(\"GET\", \"http://127.0.0.1/\", ARRAY END, EMPTY STRING, -1, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).is_failure())\n"
        "\tprint(https::request(\"GET\", \"http://127.0.0.1/\", ARRAY END, EMPTY STRING, 101, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).is_failure())\n"
        "\tprint(https::request(\"GET\", \"http://127.0.0.1/\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, \"http://user:pass@127.0.0.1:8080\", EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).is_failure())\n"
        "\tprint(https::request(\"GET\", \"http://127.0.0.1/\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, \"gopher://127.0.0.1:70\", EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).is_failure())\n"
        "\tprint(https::request(\"GET\", \"http://127.0.0.1/\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, \"socks5://user:pass@127.0.0.1:1080\", EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).is_failure())\n"
        "\tprint(https::request(\"GET\", \"http://127.0.0.1/\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, \"socks5h://127.0.0.1/path\", EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).is_failure())\n"
        "\tprint(https::request(\"GET\", \"http://127.0.0.1/\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, \"http://127.0.0.1:8080\", EMPTY STRING, \"secret\", FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).is_failure())\n"
        "\tprint(https::request(\"GET\", \"http://127.0.0.1/\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, \"127.0.0.1:8080\", EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).is_failure())\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n"
        "true\ntrue\n",
        result.output);
}

static void test_content_length_last_header(void) {
    /* Regression: Content-Length as the final header line was
       truncated by one byte, so the body lost its last byte
       (or the length read as empty for a zero body). */
    RunningServer running;
    const char *responses[1];
    char source[4096];
    RunResult result;
    responses[0] =
        "HTTP/1.1 200 OK\r\nConnection: close\r\n"
        "Content-Length: 5\r\n\r\nhello";
    start_scripted(&running, 1, responses);
    snprintf(source, sizeof source,
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tprint(https::get_any_scheme(\"http://127.0.0.1:%d/\").value_or(\"ERR\"))\n"
             "END FUNCTION main\n",
             running.server.port);
    result = run_source(source);
    join_server(&running);
    TEST_ASSERT_EQUAL_STRING("hello\n", result.output);
}

static void test_explicit_proxy_precedence(void) {
    /* An explicit proxy wins over a hostile environment:
       NO_PROXY=* must not bypass a named proxy, even with
       use_env_proxy set. The typed surface over this call is
       exercised by examples/https.frey. */
    RunningServer proxy;
    const char *responses[1];
    char source[4096];
    RunResult result;
    responses[0] =
        "HTTP/1.1 200 OK\r\nContent-Length: 9\r\n"
        "Connection: close\r\n\r\nvia proxy";
    start_scripted(&proxy, 1, responses);
    snprintf(source, sizeof source,
             "FROM std IMPORT env\n"
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tenv::set(\"NO_PROXY\", \"*\")\n"
             "\tenv::set(\"no_proxy\", \"*\")\n"
             "\tprint(https::request(\"GET\", \"http://example.invalid/\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, \"http://127.0.0.1:%d\", EMPTY STRING, EMPTY STRING, TRUE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
             "\tenv::set(\"NO_PROXY\", EMPTY STRING)\n"
             "\tenv::set(\"no_proxy\", EMPTY STRING)\n"
             "END FUNCTION main\n",
             proxy.server.port);
    result = run_source(source);
    join_server(&proxy);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("via proxy\n", result.output);
}

static void test_env_proxy_userinfo_rejected(void) {
    /* Credentials in an environment proxy value are never
       picked up silently. */
    RunResult result = run_source(
        "FROM std IMPORT env\n"
        "FROM std IMPORT https\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tenv::set(\"HTTP_PROXY\", \"http://user:pass@127.0.0.1:8080\")\n"
        "\tenv::set(\"http_proxy\", \"http://user:pass@127.0.0.1:8080\")\n"
        "\tenv::set(\"NO_PROXY\", EMPTY STRING)\n"
        "\tenv::set(\"no_proxy\", EMPTY STRING)\n"
        "\tMATCH https::request(\"GET\", \"http://127.0.0.1/\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, TRUE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END):\n"
        "\t\tCASE Success(IMMUTABLE VALUE body):\n"
        "\t\t\tprint(\"unexpected ok\")\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message.contains(\"explicitly\"))\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tenv::set(\"HTTP_PROXY\", EMPTY STRING)\n"
        "\tenv::set(\"http_proxy\", EMPTY STRING)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("true\n", result.output);
}

static void test_http_request_full_native(void) {
    /* Status, duplicate headers in wire order, and body as
       typed values from the native full forms, sync and
       async; a 404 is Success. The typed HttpResponse surface
       over the same values is covered in https_test.frey,
       because run_source does not load std imports. */
    RunningServer running;
    const char *responses[2];
    char source[8192];
    RunResult result;
    responses[0] =
        "HTTP/1.1 404 Not Found\r\nX-Tag: one\r\n"
        "Content-Type: text/plain\r\nX-Tag: two\r\n"
        "Content-Length: 7\r\nConnection: close\r\n\r\nmissing";
    responses[1] = responses[0];
    start_scripted(&running, 2, responses);
    snprintf(source, sizeof source,
             "FROM std::asynchronous IMPORT block_on_task\n"
             "FROM std IMPORT https\n"
             "PRIVATE ASYNCHRONOUS FUNCTION fetch() RETURNS IMMUTABLE VALUE Future OF string:\n"
             "\tMATCH AWAIT https::request_full_asynchronous(\"GET\", \"http://127.0.0.1:%d/x\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END):\n"
             "\t\tCASE Success(IMMUTABLE VALUE parts):\n"
             "\t\t\tIMMUTABLE VALUE VARIABLE status: integer = parts.status\n"
             "\t\t\tIMMUTABLE VALUE VARIABLE headers: ARRAY OF string = parts.headers\n"
             "\t\t\tIMMUTABLE VALUE VARIABLE body: string = parts.body\n"
             "\t\t\tIMMUTABLE VALUE VARIABLE cookies: ARRAY OF string = parts.cookies\n"
             "\t\t\tIMMUTABLE VALUE VARIABLE version: string = parts.version\n"
             "\t\t\tRETURN \"{status}:{body}\"\n"
             "\t\tEND\n"
             "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
             "\t\t\tRETURN message\n"
             "\t\tEND\n"
             "\tEND\n"
             "END FUNCTION fetch\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tMATCH https::request_full(\"GET\", \"http://127.0.0.1:%d/x\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END):\n"
             "\t\tCASE Success(IMMUTABLE VALUE parts):\n"
             "\t\t\tIMMUTABLE VALUE VARIABLE status: integer = parts.status\n"
             "\t\t\tIMMUTABLE VALUE VARIABLE headers: ARRAY OF string = parts.headers\n"
             "\t\t\tIMMUTABLE VALUE VARIABLE body: string = parts.body\n"
             "\t\t\tIMMUTABLE VALUE VARIABLE cookies: ARRAY OF string = parts.cookies\n"
             "\t\t\tIMMUTABLE VALUE VARIABLE version: string = parts.version\n"
             "\t\t\tprint(status)\n"
             "\t\t\tprint(len(headers))\n"
             "\t\t\tprint(headers AT 0)\n"
             "\t\t\tprint(headers AT 2)\n"
             "\t\t\tprint(body)\n"
             "\t\tEND\n"
             "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
             "\t\t\tprint(message)\n"
             "\t\tEND\n"
             "\tEND\n"
             "\tprint(block_on_task(fetch()))\n"
             "END FUNCTION main\n",
             running.server.port, running.server.port);
    result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    join_server(&running);
    TEST_ASSERT_EQUAL_STRING(
        "404\n5\nX-Tag: one\nX-Tag: two\nmissing\n404:missing\n",
        result.output);
}

static void test_socks5h_remote_dns_auth(void) {
    /* socks5h sends the hostname to the proxy; credentials
       are RFC 1929 username/password, offered as the only
       method; the tunneled request is origin-form. */
    RunningServer origin;
    RunningServer proxy;
    const char *origin_responses[1];
    char source[4096];
    RunResult result;
    static const unsigned char expected_greeting[3] = {5, 1, 2};
    static const unsigned char expected_auth[] = {
        1, 5, 'a', 'l', 'i', 'c', 'e', 6,
        's', 'e', 'c', 'r', 'e', 't'};
    static const unsigned char expected_connect[] = {
        5, 1, 0, 3, 15, 'e', 'x', 'a', 'm', 'p', 'l', 'e', '.',
        'i', 'n', 'v', 'a', 'l', 'i', 'd', 0, 80};
    origin_responses[0] =
        "HTTP/1.1 200 OK\r\nContent-Length: 9\r\n"
        "Connection: close\r\n\r\nvia socks";
    start_scripted(&origin, 1, origin_responses);
    start_socks(&proxy, origin.server.port, -1, 0, 0);
    snprintf(source, sizeof source,
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tprint(https::request(\"GET\", \"http://example.invalid/path\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, \"socks5h://127.0.0.1:%d\", \"alice\", \"secret\", FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
             "END FUNCTION main\n",
             proxy.server.port);
    result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    join_server(&proxy);
    join_server(&origin);
    TEST_ASSERT_EQUAL_STRING("via socks\n", result.output);
    TEST_ASSERT_EQUAL_MEMORY(expected_greeting,
                             proxy.server.captured, 3);
    TEST_ASSERT_EQUAL_MEMORY(expected_auth,
                             proxy.server.captured + 3,
                             sizeof expected_auth);
    TEST_ASSERT_EQUAL_MEMORY(
        expected_connect,
        proxy.server.captured + 3 + sizeof expected_auth,
        sizeof expected_connect);
    TEST_ASSERT_NOT_NULL(
        strstr(origin.server.captured, "GET /path HTTP/1.1"));
    TEST_ASSERT_NULL(
        strstr(origin.server.captured, "Proxy-Authorization"));
}

static void test_socks5_local_dns_tls(void) {
    /* socks5 resolves locally: the CONNECT carries the
       resolved loopback address for localhost, no auth
       method is offered without credentials, and TLS to the
       origin is verified through the tunnel. */
    RunningServer origin;
    RunningServer proxy;
    char *ca = escaped(TEST_CA_PEM);
    char source[8192];
    RunResult result;
    static const unsigned char expected_greeting[3] = {5, 1, 0};
    start_server(&origin, 1, 1, CHUNKED_RESPONSE);
    start_socks(&proxy, origin.server.port, -1, 0, 0);
    snprintf(source, sizeof source,
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tIMMUTABLE VALUE VARIABLE ca: string = \"%s\"\n"
             "\tprint(https::request(\"GET\", \"https://localhost:%d/hello\", ARRAY END, EMPTY STRING, 10, FALSE, ca, \"socks5://127.0.0.1:%d\", EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
             "END FUNCTION main\n",
             ca, origin.server.port, proxy.server.port);
    result = run_source(source);
    join_server(&proxy);
    join_server(&origin);
    free(ca);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("hello https\n", result.output);
    TEST_ASSERT_EQUAL_MEMORY(expected_greeting,
                             proxy.server.captured, 3);
    /* CONNECT: version, command, reserved, then the locally
       resolved loopback address. libcurl's resolver may
       return IPv4 127.0.0.1 or IPv6 ::1 for localhost;
       either proves local resolution (a hostname would be
       address type 3). */
    TEST_ASSERT_EQUAL_UINT8(5, proxy.server.captured[3]);
    TEST_ASSERT_EQUAL_UINT8(1, proxy.server.captured[4]);
    if (proxy.server.captured[6] == 1) {
        TEST_ASSERT_EQUAL_UINT8(127, proxy.server.captured[7]);
        TEST_ASSERT_EQUAL_UINT8(1, proxy.server.captured[10]);
    } else {
        TEST_ASSERT_EQUAL_UINT8(4, proxy.server.captured[6]);
        TEST_ASSERT_EQUAL_UINT8(1, proxy.server.captured[22]);
    }
    TEST_ASSERT_NOT_NULL(
        strstr(origin.server.captured, "GET /hello "));
}

static void test_socks5_auth_failures(void) {
    /* No credentials but the proxy demands auth; wrong
       password; CONNECT refused. Each is Failure with the
       reason named, never a silent downgrade. */
    static const struct {
        int method_reply;
        int auth_status;
        int reply_code;
        const char *username;
        const char *password;
        const char *needle;
    } cases[] = {
        {0xFF, 0, 0, "", "", "requires authentication"},
        {-1, 1, 0, "alice", "wrong", "authentication failed"},
        {-1, 0, 5, "alice", "secret", "connection refused"},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        RunningServer proxy;
        char source[4096];
        RunResult result;
        start_socks(&proxy, 1, cases[i].method_reply,
                    cases[i].auth_status, cases[i].reply_code);
        {
            char username_literal[64];
            char password_literal[64];
            string_literal(username_literal,
                           sizeof username_literal,
                           cases[i].username);
            string_literal(password_literal,
                           sizeof password_literal,
                           cases[i].password);
            snprintf(source, sizeof source,
                 "FROM std IMPORT https\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tMATCH https::request(\"GET\", \"http://example.invalid/\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, \"socks5h://127.0.0.1:%d\", %s, %s, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END):\n"
                 "\t\tCASE Success(IMMUTABLE VALUE body):\n"
                 "\t\t\tprint(\"unexpected ok\")\n"
                 "\t\tEND\n"
                 "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
                 "\t\t\tprint(message.contains(\"%s\"))\n"
                 "\t\tEND\n"
                 "\tEND\n"
                 "END FUNCTION main\n",
                 proxy.server.port, username_literal,
                 password_literal, cases[i].needle);
        }
        result = run_source(source);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        join_server(&proxy);
        TEST_ASSERT_EQUAL_STRING("true\n", result.output);
    }
}

static void test_https_proxy_absolute_and_connect(void) {
    /* https:// proxy: TLS to the proxy verified against the
       proxy host, absolute-form for http targets inside it,
       CONNECT plus nested origin TLS for https targets.
       Proxy credentials stay in the proxy layer. */
    char *ca = escaped(TEST_CA_PEM);
    {
        RunningServer proxy;
        char source[8192];
        RunResult result;
        start_server(&proxy, 1, 1,
                     "HTTP/1.1 200 OK\r\nContent-Length: 9\r\n"
                     "Connection: close\r\n\r\nvia proxy");
        snprintf(source, sizeof source,
                 "FROM std IMPORT https\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tIMMUTABLE VALUE VARIABLE ca: string = \"%s\"\n"
                 "\tprint(https::request(\"GET\", \"http://example.invalid/path\", ARRAY END, EMPTY STRING, 10, FALSE, ca, \"https://localhost:%d\", \"alice\", \"secret\", FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
                 "END FUNCTION main\n",
                 ca, proxy.server.port);
        result = run_source(source);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        join_server(&proxy);
        TEST_ASSERT_EQUAL_STRING("via proxy\n", result.output);
        TEST_ASSERT_NOT_NULL(strstr(
            proxy.server.captured,
            "GET http://example.invalid/path HTTP/1.1"));
        /* No credential preemptively; this proxy never
           challenges. */
        TEST_ASSERT_NULL(strstr(proxy.server.captured,
                                "Proxy-Authorization"));
    }
    {
        RunningServer origin;
        RunningServer proxy;
        char source[8192];
        RunResult result;
        start_server(&origin, 1, 1, CHUNKED_RESPONSE);
        start_tls_proxy(&proxy, origin.server.port);
        snprintf(source, sizeof source,
                 "FROM std IMPORT https\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tIMMUTABLE VALUE VARIABLE ca: string = \"%s\"\n"
                 "\tprint(https::request(\"GET\", \"https://localhost:%d/hello\", ARRAY END, EMPTY STRING, 10, FALSE, ca, \"https://localhost:%d\", \"alice\", \"secret\", FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
                 "END FUNCTION main\n",
                 ca, origin.server.port, proxy.server.port);
        result = run_source(source);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        join_server(&proxy);
        join_server(&origin);
        TEST_ASSERT_EQUAL_STRING("hello https\n", result.output);
        TEST_ASSERT_NOT_NULL(
            strstr(proxy.server.captured, "CONNECT localhost:"));
        TEST_ASSERT_NULL(strstr(proxy.server.captured,
                                "Proxy-Authorization"));
        TEST_ASSERT_NOT_NULL(
            strstr(origin.server.captured, "GET /hello "));
        TEST_ASSERT_NULL(
            strstr(origin.server.captured, "Proxy-Authorization"));
    }
    free(ca);
}

static void digest_hex(const char *text, char *out) {
    unsigned char digest[32];
    size_t i;
    mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
               (const unsigned char *)text, strlen(text), digest);
    for (i = 0; i < 32; i++) {
        snprintf(out + i * 2, 3, "%02x", digest[i]);
    }
    out[64] = '\0';
}

static void test_proxy_digest_auth(void) {
    /* A 407 Digest challenge (SHA-256, qop=auth) is answered
       by libcurl directly; the response hash is
       verified exactly from the cnonce and nc curl sent.
       CONNECT challenges are answered the same way with the
       authority as uri. */
    {
        RunningServer proxy;
        const char *responses[2];
        char source[4096];
        RunResult result;
        const char *cnonce_at;
        char cnonce[64];
        char ha1[65];
        char ha2[65];
        char material[512];
        char expected[65];
        responses[0] =
            "HTTP/1.1 407 Proxy Authentication Required\r\n"
            "Proxy-Authenticate: Digest realm=\"proxy\", "
            "nonce=\"abc123\", qop=\"auth\", "
            "algorithm=SHA-256, opaque=\"xyz\"\r\n"
            "Content-Length: 0\r\n"
            "Proxy-Connection: close\r\n\r\n";
        responses[1] =
            "HTTP/1.1 200 OK\r\nContent-Length: 9\r\n"
            "Connection: close\r\n\r\nvia proxy";
        start_scripted(&proxy, 2, responses);
        snprintf(source, sizeof source,
                 "FROM std IMPORT https\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tprint(https::request(\"GET\", \"http://example.invalid/path\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, \"http://127.0.0.1:%d\", \"alice\", \"secret\", FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
                 "END FUNCTION main\n",
                 proxy.server.port);
        result = run_source(source);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        join_server(&proxy);
        TEST_ASSERT_EQUAL_STRING("via proxy\n", result.output);
        TEST_ASSERT_NOT_NULL(strstr(
            proxy.server.captured,
            "Proxy-Authorization: Digest username=\"alice\", "
            "realm=\"proxy\", nonce=\"abc123\", "
            "uri=\"/path\""));
        TEST_ASSERT_NOT_NULL(strstr(proxy.server.captured,
                                    "opaque=\"xyz\""));
        cnonce_at = strstr(proxy.server.captured, "cnonce=\"");
        TEST_ASSERT_NOT_NULL(cnonce_at);
        {
            const char *cnonce_end = strchr(cnonce_at + 8, '"');
            const char *nc_at =
                strstr(proxy.server.captured, "nc=");
            char nc[16];
            TEST_ASSERT_NOT_NULL(cnonce_end);
            TEST_ASSERT_TRUE(cnonce_end - (cnonce_at + 8) <
                             (long)sizeof cnonce);
            memcpy(cnonce, cnonce_at + 8,
                   (size_t)(cnonce_end - (cnonce_at + 8)));
            cnonce[cnonce_end - (cnonce_at + 8)] = '\0';
            TEST_ASSERT_NOT_NULL(nc_at);
            memcpy(nc, nc_at + 3, 8);
            nc[8] = '\0';
            digest_hex("alice:proxy:secret", ha1);
            digest_hex("GET:/path", ha2);
            snprintf(material, sizeof material,
                     "%s:abc123:%s:%s:auth:%s", ha1, nc, cnonce,
                     ha2);
        }
        digest_hex(material, expected);
        snprintf(material, sizeof material, "response=\"%s\"",
                 expected);
        TEST_ASSERT_NOT_NULL(strstr(proxy.server.captured,
                                    material));
    }
    {
        RunningServer proxy;
        const char *responses[2];
        char source[4096];
        RunResult result;
        responses[0] =
            "HTTP/1.1 407 Proxy Authentication Required\r\n"
            "Proxy-Authenticate: Digest realm=\"proxy\", "
            "nonce=\"abc123\", algorithm=MD5\r\n"
            "Content-Length: 0\r\n"
            "Proxy-Connection: close\r\n\r\n";
        responses[1] =
            "HTTP/1.1 407 Proxy Authentication Required\r\n"
            "Proxy-Authenticate: Basic\r\n"
            "Content-Length: 0\r\n\r\n";
        start_scripted(&proxy, 2, responses);
        snprintf(source, sizeof source,
                 "FROM std IMPORT https\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tMATCH https::request(\"GET\", \"https://example.invalid/\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, \"http://127.0.0.1:%d\", \"alice\", \"secret\", FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END):\n"
                 "\t\tCASE Success(IMMUTABLE VALUE body):\n"
                 "\t\t\tprint(\"unexpected ok\")\n"
                 "\t\tEND\n"
                 "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
                 "\t\t\tprint(message.contains(\"407\"))\n"
                 "\t\tEND\n"
                 "\tEND\n"
                 "END FUNCTION main\n",
                 proxy.server.port);
        result = run_source(source);
        join_server(&proxy);
        TEST_ASSERT_EQUAL_STRING("true\n", result.output);
        TEST_ASSERT_NOT_NULL(strstr(
            proxy.server.captured,
            "Proxy-Authorization: Digest username=\"alice\""));
        TEST_ASSERT_NOT_NULL(strstr(
            proxy.server.captured,
            "uri=\"example.invalid:443\""));
    }
}

static void test_no_proxy_ipv6_and_all_proxy(void) {
    /* NO_PROXY matching is libcurl's: IPv6 CIDR and exact
       address matching bypass an environment proxy for a
       [::1] origin; a bracketed CIDR token and a
       non-matching CIDR do not. ALL_PROXY is the fallback
       when the scheme variable is unset. */
    static const struct {
        const char *no_proxy;
        int via_proxy;
    } cases[] = {
        {"::1/128", 0},
        {"[::1]/128", 1},
        {"0:0::1", 0},
        {"fd00::/8", 1},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        RunningServer origin;
        RunningServer proxy;
        const char *proxy_responses[1];
        char source[4096];
        RunResult result;
        proxy_responses[0] =
            "HTTP/1.1 200 OK\r\nContent-Length: 9\r\n"
            "Connection: close\r\n\r\nvia proxy";
        if (!start_ipv6_origin(
                &origin,
                "HTTP/1.1 200 OK\r\nContent-Length: 6\r\n"
                "Connection: close\r\n\r\ndirect")) {
            TEST_IGNORE_MESSAGE("IPv6 loopback unavailable");
        }
        start_scripted(&proxy, cases[i].via_proxy ? 1 : 0,
                       proxy_responses);
        snprintf(source, sizeof source,
                 "FROM std IMPORT env\n"
                 "FROM std IMPORT https\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tenv::set(\"HTTP_PROXY\", \"http://127.0.0.1:%d\")\n"
                 "\tenv::set(\"http_proxy\", \"http://127.0.0.1:%d\")\n"
                 "\tenv::set(\"ALL_PROXY\", EMPTY STRING)\n"
                 "\tenv::set(\"all_proxy\", EMPTY STRING)\n"
                 "\tenv::set(\"NO_PROXY\", \"%s\")\n"
                 "\tenv::set(\"no_proxy\", \"%s\")\n"
                 "\tprint(https::request(\"GET\", \"http://[::1]:%d/\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, TRUE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
                 "\tenv::set(\"HTTP_PROXY\", EMPTY STRING)\n"
                 "\tenv::set(\"http_proxy\", EMPTY STRING)\n"
                 "\tenv::set(\"NO_PROXY\", EMPTY STRING)\n"
                 "\tenv::set(\"no_proxy\", EMPTY STRING)\n"
                 "END FUNCTION main\n",
                 proxy.server.port, proxy.server.port,
                 cases[i].no_proxy, cases[i].no_proxy,
                 origin.server.port);
        result = run_source(source);
        join_server(&proxy);
        if (cases[i].via_proxy) {
            /* The origin saw no connection and its thread is
               still in accept; one wakeup connection releases
               it so the join returns. */
            TestSocket wake = socket(AF_INET6, SOCK_STREAM, 0);
            if (wake != TEST_INVALID_SOCKET) {
                struct sockaddr_in6 address;
                memset(&address, 0, sizeof address);
                address.sin6_family = AF_INET6;
                address.sin6_addr.s6_addr[15] = 1;
                address.sin6_port =
                    htons((unsigned short)origin.server.port);
                test_connect_timeout(
                    wake, (struct sockaddr *)&address,
                    sizeof address, TEST_IO_TIMEOUT_MS);
                test_close(wake);
            }
        }
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        join_server(&origin);
        TEST_ASSERT_EQUAL_STRING(
            cases[i].via_proxy ? "via proxy\n" : "direct\n",
            result.output);
    }
    {
        /* ALL_PROXY fallback, with a socks5h value. */
        RunningServer origin;
        RunningServer proxy;
        const char *origin_responses[1];
        char source[4096];
        RunResult result;
        origin_responses[0] =
            "HTTP/1.1 200 OK\r\nContent-Length: 9\r\n"
            "Connection: close\r\n\r\nvia socks";
        start_scripted(&origin, 1, origin_responses);
        start_socks(&proxy, origin.server.port, -1, 0, 0);
        snprintf(source, sizeof source,
                 "FROM std IMPORT env\n"
                 "FROM std IMPORT https\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tenv::set(\"HTTP_PROXY\", EMPTY STRING)\n"
                 "\tenv::set(\"http_proxy\", EMPTY STRING)\n"
                 "\tenv::set(\"ALL_PROXY\", \"socks5h://127.0.0.1:%d\")\n"
                 "\tenv::set(\"all_proxy\", \"socks5h://127.0.0.1:%d\")\n"
                 "\tenv::set(\"NO_PROXY\", EMPTY STRING)\n"
                 "\tenv::set(\"no_proxy\", EMPTY STRING)\n"
                 "\tprint(https::request(\"GET\", \"http://example.invalid/\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, TRUE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
                 "\tenv::set(\"ALL_PROXY\", EMPTY STRING)\n"
                 "\tenv::set(\"all_proxy\", EMPTY STRING)\n"
                 "END FUNCTION main\n",
                 proxy.server.port, proxy.server.port);
        result = run_source(source);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        join_server(&proxy);
        join_server(&origin);
        TEST_ASSERT_EQUAL_STRING("via socks\n", result.output);
    }
}


static void test_http_timeouts(void) {
    RunningServer running;
    const char *responses[1];
    char source[4096];
    RunResult result;
    responses[0] =
        "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n"
        "Connection: close\r\n\r\nok";
    /* Read inactivity: the server answers after 2 seconds,
       the read timeout is 200 ms. */
    {
        struct ScriptedConfig config;
        memset(&config, 0, sizeof config);
        config.responses = responses;
        config.response_delay_ms = 2000;
        start_server_configured(&running, 0, 1, "", 0, 0,
                                configure_scripted, &config);
    }
    snprintf(source, sizeof source,
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tMATCH https::request(\"GET\", \"http://127.0.0.1:%d/\", ARRAY END, EMPTY STRING, 0, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 5000, 200, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END):\n"
             "\t\tCASE Success(IMMUTABLE VALUE body):\n"
             "\t\t\tprint(body)\n"
             "\t\tEND\n"
             "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
             "\t\t\tprint(\"ERR:\" + message)\n"
             "\t\tEND\n"
             "\tEND\n"
             "END FUNCTION main\n",
             running.server.port);
    result = run_source(source);
    join_server(&running);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("ERR:read timeout exceeded\n",
                             result.output);

    /* Total deadline: bytes trickle in, resetting the read
       timeout, but the total budget still fires. */
    {
        struct ScriptedConfig config;
        memset(&config, 0, sizeof config);
        config.responses = responses;
        config.trickle = 1;
        start_server_configured(&running, 0, 1, "", 0, 0,
                                configure_scripted, &config);
    }
    snprintf(source, sizeof source,
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tMATCH https::request(\"GET\", \"http://127.0.0.1:%d/\", ARRAY END, EMPTY STRING, 0, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 5000, 5000, 300, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END):\n"
             "\t\tCASE Success(IMMUTABLE VALUE body):\n"
             "\t\t\tprint(body)\n"
             "\t\tEND\n"
             "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
             "\t\t\tprint(\"ERR:\" + message)\n"
             "\t\tEND\n"
             "\tEND\n"
             "END FUNCTION main\n",
             running.server.port);
    result = run_source(source);
    join_server(&running);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("ERR:total timeout exceeded\n",
                             result.output);
}


/* Builds one encoded response with the ecosystem encoders,
   so the fixture is a real gzip/deflate/brotli stream. */
static size_t build_encoded_response(char *out, size_t out_size,
                                     const char *coding,
                                     const char *payload,
                                     int corrupt) {
    unsigned char compressed[4096];
    size_t compressed_length = 0;
    int head_length;
    if (strcmp(coding, "br") == 0) {
        size_t length = sizeof compressed;
        TEST_ASSERT_TRUE(BrotliEncoderCompress(
            5, BROTLI_DEFAULT_WINDOW, BROTLI_MODE_GENERIC,
            strlen(payload), (const uint8_t *)payload, &length,
            compressed));
        compressed_length = length;
    } else {
        z_stream stream;
        memset(&stream, 0, sizeof stream);
        TEST_ASSERT_EQUAL_INT(
            Z_OK, deflateInit2(&stream, 6, Z_DEFLATED,
                               strcmp(coding, "gzip") == 0
                                   ? 15 + 16
                                   : strcmp(coding, "deflate-raw") == 0
                                         ? -15
                                         : 15,
                               8, Z_DEFAULT_STRATEGY));
        stream.next_in = (Bytef *)payload;
        stream.avail_in = (uInt)strlen(payload);
        stream.next_out = compressed;
        stream.avail_out = sizeof compressed;
        TEST_ASSERT_EQUAL_INT(Z_STREAM_END,
                              deflate(&stream, Z_FINISH));
        compressed_length = sizeof compressed - stream.avail_out;
        deflateEnd(&stream);
    }
    if (corrupt && compressed_length > 4) {
        compressed[compressed_length / 2] ^= 0xFF;
        compressed_length -= 2; /* truncated and damaged */
    }
    head_length = snprintf(
        out, out_size,
        "HTTP/1.1 200 OK\r\nContent-Encoding: %s\r\n"
        "Content-Length: %zu\r\nConnection: close\r\n\r\n",
        strcmp(coding, "deflate-raw") == 0 ? "deflate" : coding,
        compressed_length);
    TEST_ASSERT_TRUE(head_length > 0 &&
                     (size_t)head_length + compressed_length <=
                         out_size);
    memcpy(out + head_length, compressed, compressed_length);
    return (size_t)head_length + compressed_length;
}

static RunResult run_encoded(const char *coding,
                             const char *accept, int corrupt,
                             char *captured, size_t captured_size) {
    RunningServer running;
    static char response[8192];
    size_t length = build_encoded_response(
        response, sizeof response, coding,
        "hello hello hello encoding", corrupt);
    char source[4096];
    RunResult result;
    {
        struct ScriptedConfig config;
        memset(&config, 0, sizeof config);
        config.binary_response = response;
        config.binary_response_length = length;
        start_server_configured(&running, 0, 1, "", 0, 0,
                                configure_scripted, &config);
    }
    {
        char accept_literal[128];
        string_literal(accept_literal, sizeof accept_literal,
                       accept);
    snprintf(source, sizeof source,
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tMATCH https::request(\"GET\", \"http://127.0.0.1:%d/\", ARRAY END, EMPTY STRING, 0, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", %s, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END):\n"
             "\t\tCASE Success(IMMUTABLE VALUE body):\n"
             "\t\t\tprint(body)\n"
             "\t\tEND\n"
             "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
             "\t\t\tprint(\"ERR:\" + message)\n"
             "\t\tEND\n"
             "\tEND\n"
             "END FUNCTION main\n",
             running.server.port, accept_literal);
    }
    result = run_source(source);
    join_server(&running);
    snprintf(captured, captured_size, "%s",
             running.server.captured);
    return result;
}

static void test_http_content_encoding(void) {
    static const char *const codings[] = {"gzip", "deflate",
                                          "deflate-raw", "br"};
    char captured[16384];
    RunResult result;
    size_t i;
    for (i = 0; i < sizeof codings / sizeof codings[0]; i++) {
        result = run_encoded(codings[i], "gzip, deflate, br", 0,
                             captured, sizeof captured);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_EQUAL_STRING("hello hello hello encoding\n",
                                 result.output);
        TEST_ASSERT_NOT_NULL(strstr(
            captured, "Accept-Encoding: gzip, deflate, br"));
    }
    /* Corrupt bodies are rejected, never partially decoded. */
    result = run_encoded("gzip", "gzip", 1, captured,
                         sizeof captured);
    TEST_ASSERT_EQUAL_STRING(
        "ERR:response content-encoding body is corrupt\n",
        result.output);
    result = run_encoded("br", "br", 1, captured, sizeof captured);
    TEST_ASSERT_EQUAL_STRING(
        "ERR:response content-encoding body is corrupt\n",
        result.output);
    /* A coding the caller did not accept is an error. */
    result = run_encoded("br", "gzip", 0, captured,
                         sizeof captured);
    TEST_ASSERT_EQUAL_STRING(
        "ERR:response content-encoding br was not accepted\n",
        result.output);
    /* No accept list sends no header and rejects encoding. */
    result = run_encoded("gzip", "", 0, captured,
                         sizeof captured);
    TEST_ASSERT_EQUAL_STRING(
        "ERR:response content-encoding gzip was not accepted\n",
        result.output);
    TEST_ASSERT_NULL(strstr(captured, "Accept-Encoding"));
}


static void test_http_cookie_jar(void) {
    RunningServer running;
    const char *responses[2];
    char source[8192];
    RunResult result;
    responses[0] =
        "HTTP/1.1 302 Found\r\nLocation: /next\r\n"
        "Set-Cookie: session=abc; Path=/; HttpOnly\r\n"
        "Set-Cookie: evil=1; Domain=example.com; Path=/\r\n"
        "Content-Length: 0\r\nConnection: close\r\n\r\n";
    responses[1] =
        "HTTP/1.1 200 OK\r\n"
        "Set-Cookie: theme=dark; Path=/app; Max-Age=3600\r\n"
        "Set-Cookie: session=; Path=/; Max-Age=0\r\n"
        "Content-Length: 2\r\nConnection: close\r\n\r\nok";
    start_scripted(&running, 2, responses);
    snprintf(source, sizeof source,
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tMATCH https::request_full(\"GET\", \"http://127.0.0.1:%d/start\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, TRUE, ARRAY END):\n"
             "\t\tCASE Success(IMMUTABLE VALUE parts):\n"
             "\t\t\tIMMUTABLE VALUE VARIABLE status: integer = parts.status\n"
             "\t\t\tIMMUTABLE VALUE VARIABLE headers: ARRAY OF string = parts.headers\n"
             "\t\t\tIMMUTABLE VALUE VARIABLE body: string = parts.body\n"
             "\t\t\tIMMUTABLE VALUE VARIABLE cookies: ARRAY OF string = parts.cookies\n"
             "\t\t\tIMMUTABLE VALUE VARIABLE version: string = parts.version\n"
             "\t\t\tprint(body)\n"
             "\t\t\tFOR IMMUTABLE VALUE entry: string IN cookies:\n"
             "\t\t\t\tprint(entry)\n"
             "\t\t\tEND\n"
             "\t\tEND\n"
             "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
             "\t\t\tprint(\"ERR:\" + message)\n"
             "\t\tEND\n"
             "\tEND\n"
             "END FUNCTION main\n",
             running.server.port);
    result = run_source(source);
    join_server(&running);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    /* The session cookie was sent on the redirect hop, the
       foreign-domain cookie was refused, the deletion
       removed the session cookie, and the returned jar
       holds only the theme cookie with its path. */
    TEST_ASSERT_NOT_NULL(
        strstr(running.server.captured, "Cookie: session=abc"));
    TEST_ASSERT_NULL(strstr(running.server.captured, "evil"));
    TEST_ASSERT_NOT_NULL(strstr(result.output, "ok\n"));
    TEST_ASSERT_NOT_NULL(strstr(result.output, "theme=dark"));
    TEST_ASSERT_NOT_NULL(strstr(result.output, "Path=/app"));
    TEST_ASSERT_NULL(strstr(result.output, "session"));

    /* Caller-supplied entries match by domain, path, and
       Secure; entries without the opt-in are an error. */
    {
        const char *one[1];
        one[0] = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n"
                 "Connection: close\r\n\r\nok";
        start_scripted(&running, 1, one);
        snprintf(
            source, sizeof source,
            "FROM std IMPORT https\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(https::request(\"GET\", \"http://127.0.0.1:%d/app/page\", ARRAY END, EMPTY STRING, 0, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, TRUE, ARRAY \"good=1; Domain=127.0.0.1; Path=/\", \"wrong=1; Domain=example.com; Path=/\", \"pathy=1; Domain=127.0.0.1; Path=/app\", \"elsewhere=1; Domain=127.0.0.1; Path=/other\", \"secret=1; Domain=127.0.0.1; Path=/; Secure\", \"stale=1; Domain=127.0.0.1; Path=/; Expires=1000000000\" END).value_or(\"ERR\"))\n"
            "END FUNCTION main\n",
            running.server.port);
        result = run_source(source);
        join_server(&running);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_EQUAL_STRING("ok\n", result.output);
        TEST_ASSERT_NOT_NULL(strstr(
            running.server.captured,
            "Cookie: pathy=1; secret=1; good=1"));
        TEST_ASSERT_NULL(strstr(running.server.captured,
                                "wrong"));
        TEST_ASSERT_NULL(strstr(running.server.captured,
                                "elsewhere"));
        /* libcurl treats loopback as a trustworthy origin,
           so the Secure cookie is sent over http to
           127.0.0.1; it stays withheld from non-loopback
           http origins. */
        TEST_ASSERT_NOT_NULL(strstr(running.server.captured,
                                    "secret"));
        TEST_ASSERT_NULL(strstr(running.server.captured,
                                "stale"));
    }
}


static RunResult run_mtls(const char *client_pem,
                          const char *client_key,
                          int connections) {
    RunningServer running;
    char *ca = escaped(TEST_MTLS_CA_PEM);
    char *cert = escaped(client_pem);
    char *key = escaped(client_key);
    static char source[32768];
    RunResult result;
    start_server_ex(&running, 1, connections,
                    "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n"
                    "Connection: close\r\n\r\nmtls", 0, 1);
    {
        static char ca_literal[8192];
        static char cert_literal[8192];
        static char key_literal[8192];
        string_literal(ca_literal, sizeof ca_literal, ca);
        string_literal(cert_literal, sizeof cert_literal, cert);
        string_literal(key_literal, sizeof key_literal, key);
        snprintf(source, sizeof source,
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tIMMUTABLE VALUE VARIABLE ca: string = %s\n"
             "\tIMMUTABLE VALUE VARIABLE cert: string = %s\n"
             "\tIMMUTABLE VALUE VARIABLE key: string = %s\n"
             "\tMATCH https::request(\"GET\", \"https://localhost:%d/\", ARRAY END, EMPTY STRING, 0, FALSE, ca, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, cert, key, FALSE, ARRAY END):\n"
             "\t\tCASE Success(IMMUTABLE VALUE body):\n"
             "\t\t\tprint(body)\n"
             "\t\tEND\n"
             "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
             "\t\t\tprint(\"ERR:\" + message)\n"
             "\t\tEND\n"
             "\tEND\n"
             "END FUNCTION main\n",
             ca_literal, cert_literal, key_literal,
             running.server.port);
    }
    result = run_source(source);
    join_server(&running);
    free(ca);
    free(cert);
    free(key);
    return result;
}

static void test_http_mtls(void) {
    RunResult result;
    /* The CA-signed client certificate is accepted. */
    result = run_mtls(TEST_MTLS_CLIENT_PEM, TEST_MTLS_CLIENT_KEY, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("mtls\n", result.output);
    /* No client certificate is rejected by the server. */
    result = run_mtls("", "", 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL(strstr(result.output, "ERR:"));
    /* A self-signed client certificate is rejected. */
    result = run_mtls(TEST_MTLS_OTHER_PEM, TEST_MTLS_OTHER_KEY, 1);
    TEST_ASSERT_NOT_NULL(strstr(result.output, "ERR:"));
    /* A malformed certificate is an explicit error before
       any connection opens. */
    result = run_mtls("not a pem", TEST_MTLS_CLIENT_KEY, 0);
    TEST_ASSERT_NOT_NULL(
        strstr(result.output, "client certificate did not parse"));
}


static void test_http2_h2c_and_alpn(void) {
    RunningServer running;
    char source[8192];
    RunResult result;
    /* h2c prior knowledge with the version required. */
    start_server_ex(&running, 0, 1, "", 1, 0);
    snprintf(source, sizeof source,
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tMATCH https::request_full(\"POST\", \"http://127.0.0.1:%d/submit?x=1\", ARRAY \"X-Test: yes\" END, \"payload\", 0, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"2\", EMPTY STRING, EMPTY STRING, EMPTY STRING, TRUE, ARRAY END):\n"
             "\t\tCASE Success(IMMUTABLE VALUE parts):\n"
             "\t\t\tIMMUTABLE VALUE VARIABLE status: integer = parts.status\n"
             "\t\t\tIMMUTABLE VALUE VARIABLE headers: ARRAY OF string = parts.headers\n"
             "\t\t\tIMMUTABLE VALUE VARIABLE body: string = parts.body\n"
             "\t\t\tIMMUTABLE VALUE VARIABLE cookies: ARRAY OF string = parts.cookies\n"
             "\t\t\tIMMUTABLE VALUE VARIABLE version: string = parts.version\n"
             "\t\t\tprint(version)\n"
             "\t\t\tprint(body)\n"
             "\t\t\tFOR IMMUTABLE VALUE entry: string IN cookies:\n"
             "\t\t\t\tprint(entry)\n"
             "\t\t\tEND\n"
             "\t\tEND\n"
             "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
             "\t\t\tprint(\"ERR:\" + message)\n"
             "\t\tEND\n"
             "\tEND\n"
             "END FUNCTION main\n",
             running.server.port);
    result = run_source(source);
    join_server(&running);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.output, "HTTP/2\n"), result.output);
    TEST_ASSERT_NOT_NULL(strstr(result.output, "hello h2\n"));
    TEST_ASSERT_NOT_NULL(strstr(result.output, "h2cookie=1"));
    TEST_ASSERT_NOT_NULL(
        strstr(running.server.captured, ":method: POST"));
    TEST_ASSERT_NOT_NULL(strstr(running.server.captured,
                                ":path: /submit?x=1"));
    TEST_ASSERT_NOT_NULL(
        strstr(running.server.captured, "x-test: yes"));
    TEST_ASSERT_NOT_NULL(
        strstr(running.server.captured, "payload"));

    /* Requiring HTTP/2 against an HTTP/1.1-only https server
       is an error, never a silent downgrade. */
    {
        char *ca = escaped(TEST_CA_PEM);
        start_server(&running, 1, 1, CHUNKED_RESPONSE);
        snprintf(source, sizeof source,
                 "FROM std IMPORT https\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tIMMUTABLE VALUE VARIABLE ca: string = \"%s\"\n"
                 "\tprint(https::request(\"GET\", \"https://localhost:%d/\", ARRAY END, EMPTY STRING, 0, FALSE, ca, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"2\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
                 "END FUNCTION main\n",
                 ca, running.server.port);
        result = run_source(source);
        join_server(&running);
        free(ca);
        TEST_ASSERT_EQUAL_STRING("ERR\n", result.output);
    }

    /* ALPN negotiates h2 inside TLS in auto mode. */
    {
        char *ca = escaped(TEST_CA_PEM);
        start_server_ex(&running, 1, 1, "", 1, 0);
        snprintf(source, sizeof source,
                 "FROM std IMPORT https\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tIMMUTABLE VALUE VARIABLE ca: string = \"%s\"\n"
                 "\tMATCH https::request_full(\"GET\", \"https://localhost:%d/\", ARRAY END, EMPTY STRING, 0, FALSE, ca, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END):\n"
                 "\t\tCASE Success(IMMUTABLE VALUE parts):\n"
                 "\t\t\tIMMUTABLE VALUE VARIABLE status: integer = parts.status\n"
                 "\t\t\tIMMUTABLE VALUE VARIABLE headers: ARRAY OF string = parts.headers\n"
                 "\t\t\tIMMUTABLE VALUE VARIABLE body: string = parts.body\n"
                 "\t\t\tIMMUTABLE VALUE VARIABLE cookies: ARRAY OF string = parts.cookies\n"
                 "\t\t\tIMMUTABLE VALUE VARIABLE version: string = parts.version\n"
                 "\t\t\tprint(version)\n"
                 "\t\t\tprint(body)\n"
                 "\t\tEND\n"
                 "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
                 "\t\t\tprint(\"ERR:\" + message)\n"
                 "\t\tEND\n"
                 "\tEND\n"
                 "END FUNCTION main\n",
                 ca, running.server.port);
        result = run_source(source);
        join_server(&running);
        free(ca);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL(strstr(result.output, "HTTP/2\n"));
        TEST_ASSERT_NOT_NULL(strstr(result.output, "hello h2\n"));
        TEST_ASSERT_NOT_NULL(strstr(running.server.captured,
                                    ":scheme: https"));
    }
}

/* Harness teeth: a client that never connects and a client
   that connects and goes silent must both release the
   server thread at the configured bound. Before the bounds
   existed, either case hung the suite in accept or recv
   until the Bazel timeout killed it with no test named. */
struct BoundsConfig {
    int accept_timeout_ms;
    int io_timeout_ms;
};

static void configure_bounds(TestServer *server, void *context) {
    struct BoundsConfig *config = (struct BoundsConfig *)context;
    server->accept_timeout_ms = config->accept_timeout_ms;
    server->io_timeout_ms = config->io_timeout_ms;
}

static void test_server_wait_bounds(void) {
    RunningServer running;
    struct BoundsConfig config;
    int64_t started;
    /* Missing client: accept gives up at its bound. */
    config.accept_timeout_ms = 300;
    config.io_timeout_ms = 300;
    started = test_now_ms();
    start_server_configured(&running, 0, 1, OK_FINAL, 0, 0,
                            configure_bounds, &config);
    TEST_ASSERT_TRUE(wait_server(&running, 10000));
    TEST_ASSERT_TRUE(test_now_ms() - started < 10000);
    TEST_ASSERT_EQUAL_INT(0, running.server.accepted);
    TEST_ASSERT_TRUE(running.server.accept_timed_out);
    /* Silent client: the request read gives up at its
       bound and the thread still finishes. */
    config.accept_timeout_ms = 10000;
    config.io_timeout_ms = 300;
    started = test_now_ms();
    start_server_configured(&running, 0, 1, OK_FINAL, 0, 0,
                            configure_bounds, &config);
    {
        TestSocket client = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in address;
        TEST_ASSERT_TRUE(client != TEST_INVALID_SOCKET);
        memset(&address, 0, sizeof address);
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(0x7f000001u);
        address.sin_port =
            htons((unsigned short)running.server.port);
        TEST_ASSERT_TRUE(test_connect_timeout(
            client, (struct sockaddr *)&address,
            sizeof address, 10000));
        TEST_ASSERT_TRUE(wait_server(&running, 10000));
        TEST_ASSERT_TRUE(test_now_ms() - started < 10000);
        TEST_ASSERT_EQUAL_INT(1, running.server.accepted);
        TEST_ASSERT_FALSE(running.server.accept_timed_out);
        test_close(client);
    }
}


#define RUN_HTTPS_TEST(test)                                        \
    do {                                                            \
        test_current_name = #test;                                  \
        test_current_started_ms = test_now_ms();                    \
        printf("[ RUN ] %s\n", #test);                             \
        RUN_TEST(test);                                             \
    } while (0)

int main(void) {
    /* Unbuffered output: a killed suite still shows every
       test that finished and the one that was running,
       instead of an empty log. */
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    start_watchdog();
    UNITY_BEGIN();
    RUN_HTTPS_TEST(test_https_get_ca_verified);
    RUN_HTTPS_TEST(test_https_wrong_ca_rejected);
    RUN_HTTPS_TEST(test_https_system_roots_reject_test_ca);
    RUN_HTTPS_TEST(test_async_https_get_ca);
    RUN_HTTPS_TEST(test_http_chunked_and_content_length);
    RUN_HTTPS_TEST(test_url_rejections);
    RUN_HTTPS_TEST(test_redirect_chain_relative_and_absolute);
    RUN_HTTPS_TEST(test_redirect_method_rewrite_matrix);
    RUN_HTTPS_TEST(test_redirect_cross_host_strips_credentials);
    RUN_HTTPS_TEST(test_redirect_loop_too_many_and_zero);
    RUN_HTTPS_TEST(test_redirect_downgrade_policy);
    RUN_HTTPS_TEST(test_proxy_plain_and_auth);
    RUN_HTTPS_TEST(test_proxy_auth_failure_407);
    RUN_HTTPS_TEST(test_proxy_connect_tls_tunnel);
    RUN_HTTPS_TEST(test_proxy_env_opt_in_and_no_proxy);
    RUN_HTTPS_TEST(test_async_http_request_redirect);
    RUN_HTTPS_TEST(test_http_request_validation);
    RUN_HTTPS_TEST(test_content_length_last_header);
    RUN_HTTPS_TEST(test_explicit_proxy_precedence);
    RUN_HTTPS_TEST(test_env_proxy_userinfo_rejected);
    RUN_HTTPS_TEST(test_http_request_full_native);
    RUN_HTTPS_TEST(test_socks5h_remote_dns_auth);
    RUN_HTTPS_TEST(test_socks5_local_dns_tls);
    RUN_HTTPS_TEST(test_socks5_auth_failures);
    RUN_HTTPS_TEST(test_https_proxy_absolute_and_connect);
    RUN_HTTPS_TEST(test_proxy_digest_auth);
    RUN_HTTPS_TEST(test_no_proxy_ipv6_and_all_proxy);
    RUN_HTTPS_TEST(test_http_timeouts);
    RUN_HTTPS_TEST(test_http_content_encoding);
    RUN_HTTPS_TEST(test_http_cookie_jar);
    RUN_HTTPS_TEST(test_http_mtls);
    RUN_HTTPS_TEST(test_http2_h2c_and_alpn);
    RUN_HTTPS_TEST(test_server_wait_bounds);
    return UNITY_END();
}
