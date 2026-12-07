#include "http_response.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

response *make_response(const char *in_body, const char *status_code,
                        const char *mime_type, const char *compression,
                        unsigned int close_connection) {
  response *res = malloc(sizeof(*res));
  size_t content_size = (in_body != NULL) ? strlen(in_body) : 0;
  unsigned int has_content = content_size > 0;

  char should_compress =
      compression != NULL && strcmp(compression, "gzip") == 0;

  unsigned char *buf = NULL;

  if (has_content && should_compress) {
    z_stream defstream;
    defstream.zalloc = Z_NULL;
    defstream.zfree = Z_NULL;
    defstream.opaque = Z_NULL;

    if (deflateInit2(&defstream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8,
                     Z_DEFAULT_STRATEGY) != Z_OK) {
      free(res);
      return NULL;
    }

    size_t bound = (size_t)deflateBound(&defstream, (uLong)content_size) + 32;
    buf = malloc(bound);

    if (buf == NULL) {
      deflateEnd(&defstream);
      free(res);
      return NULL;
    }

    defstream.next_in = (Bytef *)in_body;
    defstream.avail_in = (uInt)content_size;
    defstream.next_out = buf;
    defstream.avail_out = (uInt)bound;

    int ret = deflate(&defstream, Z_FINISH);
    if (ret != Z_STREAM_END) {
      free(buf);
      free(res);
      deflateEnd(&defstream);
      return NULL;
    }

    content_size = defstream.total_out;
    deflateEnd(&defstream);
  }

  char *headers = NULL;
  size_t headers_len = 0;
  FILE *out = open_memstream(&headers, &headers_len);

  if (out == NULL) {
    free(res);
    free(buf);
    return NULL;
  }

  fprintf(out, "HTTP/1.1 %s\r\n", status_code);

  if (has_content) {
    mime_type &&fprintf(out, "Content-Type: %s\r\n", mime_type);
    should_compress &&fprintf(out, "Content-Encoding: gzip\r\n");
  }

  fprintf(out, "Content-Length: %zu\r\n", content_size);

  if (close_connection) {
    fprintf(out, "Connection: close\r\n");
  }

  fprintf(out, "\r\n");

  if (fclose(out) != 0) {
    free(headers);
    free(res);
    free(buf);
    return NULL;
  }

  size_t hdr_bytes = (size_t)headers_len;
  size_t total_bytes = hdr_bytes + content_size;

  char *response = malloc(total_bytes + 1);

  if (response == NULL) {
    free(buf);
    free(headers);
    free(res);
    return NULL;
  }

  memcpy(response, headers, headers_len);
  free(headers);

  if (has_content && should_compress) {
    memcpy(response + hdr_bytes, buf, content_size);
    free(buf);
  } else {
    memcpy(response + hdr_bytes, in_body, content_size);
  }

  response[total_bytes] = '\0';
  res->content = response;
  res->size = total_bytes;

  return res;
}

void clean_response(response *res) {
  free(res->content);
  free(res);
}
