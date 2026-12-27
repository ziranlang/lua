#ifndef ZIRAN_LUA_SORT_NUMBERS_H
#define ZIRAN_LUA_SORT_NUMBERS_H

/* Lua 5.1 quicksort over plain numbers in memory: with no order function
 * and only numbers other than NaN, no comparison can run Lua or see the
 * table, and the median of three keeps both scans inside the range, so the
 * result is the same as sorting the table in place. Index 0 is unused, so
 * the indices match Lua's. */
static void sort_numbers(double *v, long l, long u) {
  while (l < u) {
    if (v[u] < v[l]) {
      double x = v[l];
      v[l] = v[u];
      v[u] = x;
    }
    if (u - l == 1) {
      break;
    }
    long i = (l + u) / 2;
    if (v[i] < v[l]) {
      double x = v[i];
      v[i] = v[l];
      v[l] = x;
    } else if (v[u] < v[i]) {
      double x = v[i];
      v[i] = v[u];
      v[u] = x;
    }
    if (u - l == 2) {
      break;
    }
    double pivot = v[i];
    v[i] = v[u - 1];
    v[u - 1] = pivot;
    i = l;
    long j = u - 1;
    for (;;) {
      while (v[++i] < pivot) {
      }
      while (pivot < v[--j]) {
      }
      if (j < i) {
        break;
      }
      double x = v[i];
      v[i] = v[j];
      v[j] = x;
    }
    double x = v[u - 1];
    v[u - 1] = v[i];
    v[i] = x;
    if (i - l < u - i) {
      j = l;
      i = i - 1;
      l = i + 2;
    } else {
      j = i + 1;
      i = u;
      u = j - 2;
    }
    sort_numbers(v, j, i);
  }
}

#endif
