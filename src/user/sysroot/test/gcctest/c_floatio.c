/* 浮点数的输入输出: printf的 %f %e %g %a, strtod、strtof, scanf; 预期值与glibc相同 */
#include "check.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static void fmt_(const char *want, const char *got, int line)
{
	check_count++;
	if (strcmp(want, got)) {
		check_fails++;
		printf("FAIL %s:%d: got '%s', want '%s'\n", __FILE__, line, got, want);
	}
}
static char buf[400];
#define FMT(want, ...) (sprintf(buf, __VA_ARGS__), fmt_(want, buf, __LINE__))

int main(void)
{
	FMT("3.141593", "%f", 3.14159265358979);
	FMT("0.100000000000000005551", "%.21f", 0.1);
	FMT("0 2 2 4", "%.0f %.0f %.0f %.0f", 0.5, 1.5, 2.5, 3.5);        /* 一半时取偶数 */
	FMT("0.1 0.3 0.9", "%.1f %.1f %.1f", 0.125, 0.25 + 0.0625, 0.95);
	FMT("1.00", "%.2f", 0.999);
	FMT("99999999999999991611392.0", "%.1f", 1e23);
	FMT("-0.000000", "%f", -0.0);
	FMT("[   -1.50] [-1.50   ] [-0001.50] [+1.50]", "[%8.2f] [%-8.2f] [%08.2f] [%+.2f]", -1.5, -1.5, -1.5, 1.5);
	FMT("3. 3", "%#.0f %.0f", 3.0, 3.0);
	FMT("1.234568e+05 1E-10 0.000000e+00", "%e %.0E %e", 123456.789, 1e-10, 0.0);
	FMT("1.8e+308 4.940656e-324", "%.1e %e", 1.7976931348623157e308, 4.9e-324);
	FMT("0.0001 1e-05 100000 1e+06 0 1.5", "%g %g %g %g %g %g", 1e-4, 1e-5, 1e5, 1e6, 0.0, 1.5);
	FMT("0.1 0.10000000000000001 2e+02 1.50000", "%.3g %.17g %.1g %#g", 0.1, 0.1, 250.0, 1.5);
	FMT("inf -INF nan   inf", "%f %F %g %5.1f", INFINITY, -INFINITY, NAN, INFINITY);
	FMT("0x1.8p+1 0x0.0000000000001p-1022 0X1.AP+3 0x1.00p+0", "%a %a %A %.2a", 3.0, 4.9e-324, 13.0, 1.0);
	FMT("1.5 2 x 2.5", "%g %d %c %g", 1.5f, 2, 'x', 2.5);
	FMT("  0.33|0.333   ", "%*.*f|%-*.3g", 6, 2, 1.0 / 3, 8, 1.0 / 3);
	CHECK(snprintf(buf, 5, "%f", 12345.678), 12);
	CHECK(strcmp(buf, "1234"), 0);
	CHECK(snprintf(NULL, 0, "%f", 1e300), 308);

	char *end;
	const char *s = " -12.5e-1xyz";
	CHECK(strtod(s, &end) == -1.25 && strcmp(end, "xyz") == 0, 1);
	s = "1e+";
	CHECK(strtod(s, &end) == 1 && strcmp(end, "e+") == 0, 1);
	s = ".e1";
	CHECK(strtod(s, &end) == 0 && end == s, 1);
	CHECK(strtod("0x1.8p1", NULL) == 3 && strtod("0x.8", NULL) == 0.5, 1);
	CHECK(isinf(strtod("-Infinity", &end)) && *end == 0 && isnan(strtod("nan", NULL)), 1);
	CHECK(strtod("9007199254740993", NULL) == 9007199254740992.0, 1);
	CHECK(strtod("9007199254740993.00000000000000000000000000001", NULL) == 9007199254740994.0, 1);
	CHECK(isinf(strtod("1e309", NULL)) && strtod("1e-400", NULL) == 0, 1);
	CHECK(strtof("0.1", NULL) == 0.1f && strtof("1.00000017881393421514957253748434595763683319091796875", NULL) == 1.0000001f, 1);
	CHECK(atof("3.25abc") == 3.25, 1);
	/* %.17g 输出的数能还原成原来的值 */
	double x = 1;
	int bad = 0;
	for (int i = 0; i < 200; i++) {
		x = x * 1.37 + 1e-5;
		sprintf(buf, "%.17g", x);
		bad += strtod(buf, NULL) != x;
		sprintf(buf, "%.16e", 1 / x);
		bad += atof(buf) != 1 / x;
	}
	CHECK(bad, 0);

	double d = 0;
	float f = 0;
	int n = 0;
	CHECK(sscanf("3.5 -2e3,7", "%lf %f,%d", &d, &f, &n), 3);
	CHECK(d == 3.5 && f == -2000 && n == 7, 1);
	CHECK(sscanf("1.25abc", "%3lf%f", &d, &f), 2);
	CHECK(d == 1.2 && f == 5, 1);
	CHECK(sscanf("abc", "%lf", &d), 0);
	CHECK(sscanf("inf 0x10", "%lf %f", &d, &f) == 2 && isinf(d) && f == 16, 1);
	DONE();
}
