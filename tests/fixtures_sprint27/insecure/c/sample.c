/* The W3 insecure-API corpus (C): the weak-digest calls and the curl
 * verification pairs, positive and boundary-negative. */

void bad_md5(unsigned char *out) {
    MD5_CTX c;
    MD5_Init(&c); /* OC018: weak digest */
    (void)out;
}

void bad_curl(CURL *h) {
    curl_easy_setopt(h, CURLOPT_SSL_VERIFYPEER, 0); /* OC018 */
}

void good(CURL *h, unsigned char *out) {
    MY_MD5_Init(out);                               /* neg: identifier boundary */
    curl_easy_setopt(h, CURLOPT_SSL_VERIFYPEER, 1); /* neg: verification on */
    (void)h;
}
