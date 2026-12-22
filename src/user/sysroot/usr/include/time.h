/* time.h (Astra libc): Astra没有实时时钟, time()返回开机以来的秒数 */
#ifndef _TIME_H
#define _TIME_H

typedef long time_t;
typedef long clock_t;
#define CLOCKS_PER_SEC 10   /* Astra的时钟滴答是0.1秒 */

time_t time(time_t *t);
clock_t clock(void);
double difftime(time_t end, time_t start);

#endif
