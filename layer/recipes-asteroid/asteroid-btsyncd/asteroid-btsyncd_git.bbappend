FILESEXTRAPATHS:prepend := "${THISDIR}/files:"

# The internet service: as a patch, or, with PHONE_LINK_BTSYNCD_URI in the
# configuration, from a branch that has it, as
# "git://github.com/OWNER/asteroid-btsyncd.git;protocol=https;branch=feature/internet"
PHONE_LINK_BTSYNCD_URI ?= ""
PHONE_LINK_BTSYNCD_REV ?= "${AUTOREV}"
PHONE_LINK_BTSYNCD_PATCH = "file://0001-Add-an-internet-service.patch"

SRC_URI += "${PHONE_LINK_BTSYNCD_PATCH}"

PR:append = ".phonelink1"

python () {
    branch = d.getVar('PHONE_LINK_BTSYNCD_URI')
    if branch:
        # what other layers have added stays
        others = [u for u in d.getVar('SRC_URI').split()
                  if not u.startswith('git://') and u != d.getVar('PHONE_LINK_BTSYNCD_PATCH')]
        d.setVar('SRC_URI', ' '.join([branch] + others))
        d.setVar('SRCREV', d.getVar('PHONE_LINK_BTSYNCD_REV', False))
}
