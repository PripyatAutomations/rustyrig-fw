// SPDX-License-Identifier: GPL-2.0-only
/* Regression fixtures for centrally cached public SDR directories. */
#include "../receiver.public.c"
#include <assert.h>
#include <stdio.h>
int main(void) {
   const char *fm="{\"dataset\":[{\"status\":1,\"url\":\"https://fm.example.invalid/\","
      "\"name\":\"FM DX\",\"city\":\"Somewhere\",\"countryName\":\"France\"}]}";
   char *one=normalize(&sources[0],fm);
   assert(one && valid_snapshot(&sources[0],one));
   assert(strstr(one,"\"driver\":\"fmdx\""));
   assert(strstr(one,"\"ext_api\":1"));
   g_free(one);

   const char *uber="{\"instances\":[{\"host\":\"uber.example.invalid\","
      "\"public_url\":\"https://uber.example.invalid/\",\"is_online\":true,"
      "\"name\":\"Test UberSDR\",\"location\":\"Test Region\"}]}";
   one=normalize(&sources[1],uber);
   assert(one && valid_snapshot(&sources[1],one));
   assert(strstr(one,"\"driver\":\"ubersdr\""));
   g_free(one);

   const char *list="[{\"hostname\":\"sdr.example.invalid\",\"port\":8073,\"software\":\"PhantomSDR-Plus\"},"
      "{\"hostname\":\"nova.example.invalid\",\"port\":8080,\"software\":\"NovaSDR\"}]";
   one=normalize(&sources[2],list);
   assert(one && valid_snapshot(&sources[2],one));
   assert(strstr(one,"\"driver\":\"sdrlist\""));
   assert(strstr(one,"\"driver\":\"novasdr\""));
   g_free(one);

   const char *receiverbook_html=
      "<html><script>var receivers = [{\"label\":\"Public Station\","
      "\"receivers\":[{\"url\":\"https://owrx.example.invalid/\","
      "\"type\":\"openwebrx\",\"label\":\"2m and 70cm\","
      "\"version\":\"1.2.1\"}]}];</script></html>";
   one=normalize(&sources[3],receiverbook_html);
   assert(one && valid_snapshot(&sources[3],one));
   assert(strstr(one,"\"provider\":\"receiverbook\""));
   assert(strstr(one,"\"driver\":\"openwebrx\""));
   assert(strstr(one,"https://owrx.example.invalid/"));
   g_free(one);
   assert(!normalize(&sources[3],"<html>Invalid Receiverbook page</html>"));
   assert(!normalize(&sources[3],"<script>var receivers = [{\"url\":\"javascript:alert(1)\"}];</script>"));
   const char *sdrx="[{\"host\":\"iq.example.invalid\",\"port\":5555,"
      "\"protocol\":\"spyserver\",\"name\":\"Remote VHF I/Q\"},"
      "{\"url\":\"https://web.example.invalid/\",\"protocol\":\"openwebrx\","
      "\"name\":\"VHF receiver\"}]";
   one=normalize(&sources[4],sdrx);
   assert(one && valid_snapshot(&sources[4],one));
   assert(strstr(one,"\"driver\":\"spyserver\"") && strstr(one,"\"ext_api\":0"));
   assert(strstr(one,"\"driver\":\"openwebrx\""));
   g_free(one);
   assert(!normalize(&sources[4],"<html>SDRx unavailable</html>"));
   assert(!normalize(&sources[0],"{\"dataset\":[{\"status\":1,\"url\":\"javascript:alert(1)\"}]}"));
   const char *cqdx="{\"source\":\"kiwisdr.com/public\",\"updatedAt\":1796600000,"
      "\"receivers\":[{\"url\":\"https://kiwi.example.invalid\",\"name\":\"CQDX Kiwi\","
      "\"lat\":38.1,\"lon\":-81.8,\"loKhz\":10,\"hiKhz\":30000,\"users\":2,\"usersMax\":4}]}";
   one=normalize(&sources[5],cqdx);
   assert(one && valid_snapshot(&sources[5],one));
   assert(strstr(one,"\"driver\":\"kiwi\""));
   assert(strstr(one,"\"bands\":[10000,30000000]"));
   assert(strstr(one,"\"users_max\":4"));
   assert(strstr(one,"\"provider\":\"cqdx\""));
   g_free(one);
   assert(!normalize(&sources[5],"{\"source\":\"invalid\",\"updatedAt\":1796600000,\"receivers\":[]}"));
   assert(!normalize(&sources[5],"{\"source\":\"kiwisdr.com/public\",\"updatedAt\":null,\"receivers\":[]}"));
   const char *kiwi_html="<html><script>var receivers = [{\"label\":\"Kiwi SDR\","
      "\"receivers\":[{\"url\":\"http://kiwi2.example.invalid:8073/\","
      "\"label\":\"Kiwi receiver\"}]}];</script></html>";
   one=normalize(&sources[6],kiwi_html);
   assert(one && valid_snapshot(&sources[6],one));
   assert(strstr(one,"\"driver\":\"kiwi\""));
   assert(strstr(one,"\"provider\":\"receiverbook-kiwi\""));
   g_free(one);
   puts("PASS: public SDR catalogs incl. CQDX and Receiverbook Kiwi schemas");
   return 0;
}
