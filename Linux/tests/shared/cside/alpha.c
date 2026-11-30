/* Two C shared libraries define the same symbol; a program that imports it from both binds each at run time. */
int lib_version(void)
{
    return 100;
}
