#ifndef HTTP_RESPONSE_H
#define HTTP_RESPONSE_H

#include <ctype.h>
#include <stddef.h>

#define HTTP_OK "200 OK"
#define HTTP_NOT_FOUND "404 Not Found"
#define HTTP_BAD_REQUEST "400 Bad Request"
#define HTTP_CREATED "201 Created"
#define MIME_TEXT "text/plain"
#define MIME_OCTET "application/octet-stream"

typedef struct response {
  char *content;
  size_t size;
} response;

void clean_response(response *res);

response *make_response(const char *in_body, const char *status_code,
                        const char *mime_type, const char *compression,
                        unsigned int close_connection);

#endif
