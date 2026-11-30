FILESEXTRAPATHS:prepend := "${THISDIR}/files:"
SRC_URI += "file://0001-Add-a-page-for-the-phone-s-internet-connection.patch"

PR:append = ".phonelink1"

# The patch has the texts in English and Polish. In other languages they are English
# until somebody translates them; without this they would be their identifiers.
python do_untranslated() {
    import glob, os, re
    i18n = os.path.join(d.getVar('S'), 'i18n')
    english = open(os.path.join(i18n, 'asteroid-settings.en_GB.ts'), encoding='utf-8').read()
    messages = re.findall(r' *<message id="(id-internet-[^"]*)">.*?</message>\n', english, re.S)
    for ts in glob.glob(os.path.join(i18n, '*.ts')):
        with open(ts, encoding='utf-8') as f:
            text = f.read()
        new = ''
        for m in messages:
            if '"%s"' % m not in text:
                new += re.search(r' *<message id="%s">.*?</message>\n' % m, english, re.S).group(0)
        if new:
            with open(ts, 'w', encoding='utf-8') as f:
                f.write(text.replace('</context>', new + '</context>', 1))
}
addtask untranslated after do_patch before do_configure
