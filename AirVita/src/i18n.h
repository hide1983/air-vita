#ifndef AIRVITA_I18N_H
#define AIRVITA_I18N_H

/*
 * French / English texts. The language can change at any time (button in
 * the menu, "lang=fr|en" in config.txt): texts are picked when they are
 * drawn or written, TR("français", "English").
 */
extern volatile int i18n_en;
#define TR(fr, en) (i18n_en ? (en) : (fr))

#endif
