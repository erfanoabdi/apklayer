/* Android's nl_langinfo through bionic_translation: bionic's item numbers and its fixed answers (0102). */
#include <assert.h>
#include <dlfcn.h>
#include <string.h>

int main(int argc, char **argv) {
    assert(argc == 2);
    void *library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    assert(library);
    char *(*info)(int) = dlsym(library, "bionic_nl_langinfo");
    char *(*info_l)(int, void *) = dlsym(library, "bionic_nl_langinfo_l");
    assert(info && info_l);
    assert(!strcmp(info(51), ".") && !strcmp(info_l(51, NULL), "."));  /* RADIXCHAR */
    assert(!strcmp(info(1), "UTF-8") && !strcmp(info(8), "Sunday") && !strcmp(info(21), "Sat"));  /* CODESET, DAY_1, ABDAY_7 */
    assert(!strcmp(info(22), "January") && !strcmp(info(45), "Dec") && !strcmp(info(53), "^[yY]"));  /* MON_1, ABMON_12, YESEXPR */
    assert(!strcmp(info(55), "") && !strcmp(info(56), "") && !strcmp(info(-1), ""));
    return 0;
}
